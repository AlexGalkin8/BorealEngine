#include "softwaregipass.hpp"
#include "softwaregipixeltrace.hpp"
#include "radeonraysscene.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "interface/d3d12/d3d12radeonrays.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/math/aabb.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>


namespace render {

namespace {

constexpr uint32_t kGridSize = 6;
constexpr uint32_t kProbeCount = kGridSize * kGridSize * kGridSize;
constexpr size_t kRayStride = 32;
constexpr size_t kHitStride = 16;
constexpr size_t kProbeStride = 6 * (16 + 8);

struct ProbeRay
{
	math::Vector3 origin;
	float min_distance;
	math::Vector3 direction;
	float max_distance;
};

static_assert(sizeof(ProbeRay) == kRayStride);

struct ResolveConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Vector3 grid_origin;
	uint32_t show_probes;
	math::Vector3 grid_step;
};

struct ProbeViewConstants
{
	math::Matrix4x4 view_projection;
	math::Vector3 grid_origin;
	float marker_size;
	math::Vector3 grid_step;
	float inverse_width;
	float inverse_height;
};

static_assert(sizeof(ResolveConstants) == 23 * sizeof(uint32_t));
static_assert(sizeof(ProbeViewConstants) == 25 * sizeof(uint32_t));

void transition(ICommandList& commands, std::initializer_list<IBuffer*> buffers, EResourceState from, EResourceState to)
{
	for (IBuffer* buffer : buffers)
	{
		commands.transitionBuffer(*buffer, from, to);
	}
}

struct ProbeBuffers
{
	explicit ProbeBuffers(GpuResourceManager& resource_manager)
		: resources(resource_manager)
	{
	}

	ProbeBuffers(const ProbeBuffers&) = delete;
	ProbeBuffers& operator=(const ProbeBuffers&) = delete;

	IBuffer* allocate(size_t size, uint32_t stride, EBufferUsage usage, const char* name)
	{
		if (size == 0)
		{
			return nullptr;
		}
		IBuffer* buffer = resources.createBuffer({ size, 0, stride, usage });
		if (buffer)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
			buffers.push_back(buffer);
		}
		return buffer;
	}

	~ProbeBuffers()
	{
		for (IBuffer* buffer : buffers)
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
	}

	GpuResourceManager& resources;
	std::vector<IBuffer*> buffers;
};

}  // namespace


struct SoftwareGiPass::ProbeState : ProbeBuffers
{
	using ProbeBuffers::ProbeBuffers;

	uint64_t version = 0;
	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;
	IBuffer* trace_scratch = nullptr;
	IBuffer* shadow_rays = nullptr;
	IBuffer* shadow_hits = nullptr;
	IBuffer* sun_shadow_hits = nullptr;
	IBuffer* probes = nullptr;
	SoftwareGiLights lights{};
	uint32_t rays_per_probe = 0;
	uint64_t fence = 0;
	bool used = false;
	bool probes_valid = false;
};


std::unique_ptr<SoftwareGiPass> SoftwareGiPass::create(IRenderDevice& device, IPipelineStateManager& pipeline_states,
	const ITexture& white_texture, RadeonRaysScene& ray_scene)
{
	ComputePipelineDesc update{};
	update.shader_state.shader_name = "gi/software_gi_update";
	update.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 8 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	update.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(SoftwareGiLightingConstants) / sizeof(uint32_t));
	update.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
	IPipelineState* reduce = pipeline_states.createPipelineState(update);
	update.shader_state.addDefine(L"SOFTWARE_GI_SHADOW_RAYS", L"1");
	update.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	update.resource_layout_state[2] = {};
	IPipelineState* shadow_rays = pipeline_states.createPipelineState(update);

	GraphicsPipelineDesc resolve{};
	resolve.shader_state.shader_name = "gi/software_gi_resolve";
	resolve.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 7 } });
	resolve.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ResolveConstants) / sizeof(uint32_t));
	resolve.output_merger_state.addRenderTarget(kSceneLightingFormat);
	resolve.output_merger_state.depth_stencil.depth_enable = false;
	resolve.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* resolve_state = pipeline_states.createPipelineState(resolve);
	GraphicsPipelineDesc probe_view = resolve;
	probe_view.shader_state.shader_name = "gi/software_gi_probe_view";
	probe_view.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 2 } });
	probe_view.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ProbeViewConstants) / sizeof(uint32_t));
	IPipelineState* probe_view_state = pipeline_states.createPipelineState(probe_view);
	resolve.shader_state.shader_name = "gi/ssgi_composite";
	resolve.resource_layout_state = {};
	resolve.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	resolve.output_merger_state.render_targets[0].blend = EBlendMode::kAdditiveRgb;
	IPipelineState* composite = pipeline_states.createPipelineState(resolve);
	if (!shadow_rays || !reduce || !resolve_state || !composite || !probe_view_state)
	{
		return nullptr;
	}
	return std::unique_ptr<SoftwareGiPass>(
		new SoftwareGiPass(device, white_texture, ray_scene, *shadow_rays, *reduce, *resolve_state, *composite, *probe_view_state));
}


SoftwareGiLights SoftwareGiPass::makeLights(const scene::PointLight* point, const scene::DirectionalLight& sun, bool sun_shadows)
{
	SoftwareGiLights lights;
	if (point)
	{
		lights.point_position = point->position;
		lights.point_radius = point->radius;
		lights.point_gain = math::Vector3::max(point->color, math::Vector3{}) * point->intensity;
		lights.point_shadows = point->casts_shadows ? 1u : 0u;
	}
	const float direction_length_sq = sun.direction_to_light.lengthSq();
	if (sun.enabled && sun.intensity > 0.0f && std::isfinite(sun.intensity) &&
		direction_length_sq > 0.0f && std::isfinite(direction_length_sq))
	{
		lights.sun_direction = sun.direction_to_light.normalize();
		lights.sun_gain = math::Vector3::max(sun.color, math::Vector3{}) * sun.intensity;
		lights.sun_shadows = sun_shadows ? 1u : 0u;
	}
	return lights;
}


bool SoftwareGiPass::prepareScene(std::span<const StaticMeshDraw> draws, uint64_t geometry_version)
{
	return ray_scene_.prepare(draws, geometry_version, &white_texture_);
}


bool SoftwareGiPass::prepareDiffuse(SoftwareGiLights lights, uint32_t rays_per_probe, bool trace_pixels)
{
	PROFILE_CPU("Software GI");
	const auto& mesh = ray_scene_.geometry();
	const auto extent = mesh.bounds.size();
	if (mesh.vertex_count < 6 || extent.x <= 0.01f || extent.y <= 0.01f || extent.z <= 0.01f)
	{
		return false;
	}
	if (probe_state_ && probe_state_->version != mesh.version)
	{
		retired_probes_.push_back(std::move(probe_state_));
	}
	if (trace_pixels)
	{
		if (!pixel_trace_initialized_)
		{
			pixel_trace_ = SoftwareGiPixelTrace::create(device_, ray_scene_.tracer(), composite_pipeline_);
			pixel_trace_initialized_ = true;
		}
		return pixel_trace_ != nullptr;
	}
	if (std::ranges::find(kSoftwareGiRayBudgets, rays_per_probe) == std::end(kSoftwareGiRayBudgets))
	{
		rays_per_probe = kSoftwareGiDefaultRaysPerProbe;
	}
	const bool probes_ready = probe_state_ && probe_state_->rays_per_probe == rays_per_probe;
	return (probes_ready || traceProbes(rays_per_probe)) && updateProbes(lights);
}


const ITexture* SoftwareGiPass::resolve(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture* composite_target,
	bool show_probes, const SoftwareGiLights* pixel_lights, const SoftwareGiSky& sky, const RenderPassSettings& settings,
	const SharedPrimaryRays& primary)
{
	if (!ensureOutput(indirect_, receivers.depth, "SoftwareGiIndirect"))
	{
		return nullptr;
	}
	const uint32_t width = indirect_->getWidth();
	const uint32_t height = indirect_->getHeight();

	if (pixel_lights)
	{
		return resolvePixels(*pixel_trace_, camera, receivers, *indirect_, sky.isolate ? SoftwareGiLights{} : *pixel_lights,
			sky, settings, primary, composite_target);
	}

	const auto& mesh = ray_scene_.geometry();
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Software GI resolve");
	const math::Vector3 step = mesh.bounds.size() * (1.0f / kGridSize);
	const math::Vector3 origin = mesh.bounds.min + step * 0.5f;
	const ResolveConstants constants{ camera.buildInverseViewProjection(camera.getPosition()), origin, show_probes ? 1u : 0u, step };
	commands.transitionTexture(receivers.depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	commands.transitionTexture(*indirect_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	transition(commands, { probe_state_->probes }, EResourceState::kCommon, EResourceState::kShaderResource);
	commands.setPipelineState(resolve_pipeline_);
	commands.setRenderTarget(*indirect_);
	commands.setFullscreenViewport(*indirect_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::textureSRV(&receivers.normal),
		DescriptorResource::textureSRV(&receivers.base_color), DescriptorResource::textureSRV(&receivers.material),
		DescriptorResource::textureSRV(&receivers.emissive), DescriptorResource::textureSRV(&receivers.specular),
		DescriptorResource::bufferSRV(probe_state_->probes) });
	commands.setGraphicsRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	{
		PROFILE_GPU(commands, "Interpolate probes");
		commands.clearRenderTarget(*indirect_, 0.0f, 0.0f, 0.0f, 0.0f);
		commands.draw(3, 0);
	}
	if (show_probes && !commands.hasDescriptorBindingFailure())
	{
		PROFILE_GPU(commands, "Draw probe markers");
		const ProbeViewConstants marker_constants{ camera.getViewProjectionMatrix(), origin, 13.0f, step,
			1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height) };
		commands.setPipelineState(probe_view_pipeline_);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::bufferSRV(probe_state_->probes) });
		commands.setGraphicsRoot32BitConstants(1, sizeof(marker_constants) / sizeof(uint32_t), &marker_constants);
		commands.drawInstanced(6, kProbeCount, 0, 0);
	}
	const bool resolved = !commands.hasDescriptorBindingFailure();
	transition(commands, { probe_state_->probes }, EResourceState::kShaderResource, EResourceState::kCommon);
	commands.transitionTexture(*indirect_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	commands.transitionTexture(receivers.depth, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	if (resolved && composite_target)
	{
		commands.transitionTexture(*composite_target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		commands.setPipelineState(composite_pipeline_);
		commands.setRenderTarget(*composite_target);
		commands.setFullscreenViewport(*composite_target);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(indirect_) });
		commands.draw(3, 0);
		commands.transitionTexture(*composite_target, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	}
	device_.submitCommandList(commands);
	probe_state_->used = true;
	used_this_frame_ = true;
	return resolved ? indirect_ : nullptr;
}


const ITexture* SoftwareGiPass::resolveSpecular(const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	SoftwareGiLights lights, const SoftwareGiSky& sky, const RenderPassSettings& settings)
{
	PROFILE_CPU("Software specular");
	if (!specular_trace_initialized_)
	{
		specular_trace_ = SoftwareGiPixelTrace::create(device_, ray_scene_.tracer(), composite_pipeline_, true);
		specular_trace_initialized_ = true;
	}
	if (!specular_trace_ || !ensureOutput(specular_, receivers.depth, "SoftwareSpecularRadiance"))
	{
		return nullptr;
	}
	return resolvePixels(*specular_trace_, camera, receivers, *specular_, lights, sky, settings, {}, nullptr);
}


const ITexture* SoftwareGiPass::resolvePixels(SoftwareGiPixelTrace& trace, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	ITexture& output, SoftwareGiLights lights, const SoftwareGiSky& sky, const RenderPassSettings& settings,
	const SharedPrimaryRays& primary, ITexture* composite_target)
{
	const auto& mesh = ray_scene_.geometry();
	const SoftwareGiTraceGeometry geometry{
		*mesh.bvh, *mesh.vertices, *mesh.triangles, *mesh.materials, *mesh.surface_vertices, mesh.textures, mesh.trace_distance, mesh.version
	};
	lights.sun_trace_distance = mesh.trace_distance;
	used_this_frame_ = true;
	return trace.execute(camera, receivers, output, geometry, lights, sky, settings, primary, composite_target, last_use_) ? &output : nullptr;
}


bool SoftwareGiPass::ensureOutput(ITexture*& output, const ITexture& depth, const char* name)
{
	if (output && output->getWidth() == depth.getWidth() && output->getHeight() == depth.getHeight())
	{
		return true;
	}
	if (output && last_use_ != 0)
	{
		device_.waitForDirectQueue(last_use_);
	}
	ITexture::Desc desc{};
	desc.width = depth.getWidth();
	desc.height = depth.getHeight();
	desc.format = kSceneLightingFormat;
	desc.render_target = true;
	FrameTargetResize resize(device_.getResourceManager());
	resize.allocate(output, desc, name);
	return resize.apply();
}


void SoftwareGiPass::invalidatePixelHistory()
{
	if (pixel_trace_)
	{
		pixel_trace_->invalidateHistory();
	}
}


void SoftwareGiPass::invalidateSpecularHistory()
{
	if (specular_trace_)
	{
		specular_trace_->invalidateHistory();
	}
}


void SoftwareGiPass::recordSubmission(uint64_t fence)
{
	if (fence != 0)
	{
		const auto mark_use = [fence](ProbeState& probes)
		{
			if (probes.used)
			{
				probes.fence = fence;
				probes.used = false;
			}
		};
		if (probe_state_)
		{
			mark_use(*probe_state_);
		}
		for (const auto& probes : retired_probes_)
		{
			mark_use(*probes);
		}
		if (used_this_frame_)
		{
			last_use_ = fence;
			used_this_frame_ = false;
		}
	}
	std::erase_if(retired_probes_, [this](const auto& probes)
	{
		return !probes->used && (probes->fence == 0 || device_.isDirectQueueComplete(probes->fence));
	});
}


SoftwareGiPass::~SoftwareGiPass()
{
	if (last_use_)
	{
		device_.waitForDirectQueue(last_use_);
	}
	if (indirect_)
	{
		device_.getResourceManager().releaseTexture(*indirect_);
	}
	if (specular_)
	{
		device_.getResourceManager().releaseTexture(*specular_);
	}
}


SoftwareGiPass::SoftwareGiPass(IRenderDevice& device, const ITexture& white_texture, RadeonRaysScene& ray_scene,
	IPipelineState& shadow_rays,
	IPipelineState& reduce, IPipelineState& resolve, IPipelineState& composite, IPipelineState& probe_view)
	: device_(device)
	, white_texture_(white_texture)
	, ray_scene_(ray_scene)
	, shadow_rays_pipeline_(shadow_rays)
	, reduce_pipeline_(reduce)
	, resolve_pipeline_(resolve)
	, composite_pipeline_(composite)
	, probe_view_pipeline_(probe_view)
{
}


bool SoftwareGiPass::traceProbes(uint32_t rays_per_probe)
{
	PROFILE_CPU("Software GI probe rays");
	const auto& mesh = ray_scene_.geometry();
	auto next = std::make_unique<ProbeState>(device_.getResourceManager());
	next->version = mesh.version;
	next->rays_per_probe = rays_per_probe;
	const math::Vector3 step = mesh.bounds.size() * (1.0f / kGridSize);
	const math::Vector3 grid_origin = mesh.bounds.min + step * 0.5f;
	const uint32_t ray_count = kProbeCount * rays_per_probe;
	std::vector<ProbeRay> rays;
	rays.reserve(ray_count);
	for (uint32_t probe = 0; probe < kProbeCount; ++probe)
	{
		const math::Vector3 grid_index{ float(probe % kGridSize), float(probe / kGridSize % kGridSize), float(probe / (kGridSize * kGridSize)) };
		const math::Vector3 origin = grid_origin + math::Vector3{ step.x * grid_index.x, step.y * grid_index.y, step.z * grid_index.z };
		const float rotation = std::fmod(float(probe) * 2.39996323f, 6.28318531f);
		for (uint32_t i = 0; i < rays_per_probe; ++i)
		{
			const float y = 1.0f - 2.0f * (float(i) + 0.5f) / rays_per_probe;
			const float radial = std::sqrt(1.0f - y * y);
			const float angle = rotation + float(i) * 2.39996323f;
			const math::Vector3 direction{ std::cos(angle) * radial, y, std::sin(angle) * radial };
			rays.push_back({ origin, 0.006f, direction, mesh.trace_distance });
		}
	}

	constexpr auto structured = EBufferUsage::kStructured;
	constexpr auto uav = EBufferUsage::kUnorderedAccess;
	next->rays = next->allocate(ray_count * kRayStride, kRayStride, structured | uav, "SoftwareGiRays");
	next->hits = next->allocate(ray_count * kHitStride, kHitStride, structured | uav, "SoftwareGiHits");
	next->trace_scratch = next->allocate(ray_scene_.tracer().getTraceScratchSize(ray_count), 4, uav, "SoftwareGiTraceScratch");
	next->shadow_rays = next->allocate(ray_count * kRayStride, kRayStride, structured | uav, "SoftwareGiShadowRays");
	next->shadow_hits = next->allocate(ray_count * sizeof(uint32_t), sizeof(uint32_t), structured | uav, "SoftwareGiShadowHits");
	next->sun_shadow_hits = next->allocate(ray_count * sizeof(uint32_t), sizeof(uint32_t), structured | uav, "SoftwareGiSunShadowHits");
	next->probes = next->allocate(kProbeCount * kProbeStride, kProbeStride, structured | uav, "SoftwareGiProbes");
	if (!next->rays || !next->hits || !next->trace_scratch || !next->shadow_rays || !next->shadow_hits || !next->sun_shadow_hits || !next->probes)
	{
		return false;
	}

	ICommandList& trace = device_.acquireCommandList(ECommandListType::kDirect, "Software GI closest hits");
	bool traced = false;
	if (trace.uploadBuffer(*next->rays, rays.data(), rays.size() * sizeof(ProbeRay)))
	{
		transition(trace, { next->rays }, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
		transition(trace, { mesh.bvh, next->hits, next->trace_scratch }, EResourceState::kCommon, EResourceState::kUnorderedAccess);
		traced = ray_scene_.tracer().trace(trace, *mesh.bvh, *next->rays, *next->hits, *next->trace_scratch, ray_count, true,
			ERayTraceStage::kProbePrimary);
		transition(trace, { mesh.bvh, next->rays, next->hits, next->trace_scratch }, EResourceState::kUnorderedAccess, EResourceState::kCommon);
	}
	device_.submitCommandList(trace);
	next->used = true;
	used_this_frame_ = true;
	if (!traced)
	{
		retired_probes_.push_back(std::move(next));
		return false;
	}

	if (probe_state_)
	{
		retired_probes_.push_back(std::move(probe_state_));
	}
	probe_state_ = std::move(next);
	LOG_INFO("Software GI", "Traced {} probes with {} rays each.", kProbeCount, rays_per_probe);
	return true;
}


bool SoftwareGiPass::updateProbes(SoftwareGiLights lights)
{
	auto& geometry = *probe_state_;
	const auto& mesh = ray_scene_.geometry();
	const uint32_t ray_count = kProbeCount * geometry.rays_per_probe;
	lights.sun_trace_distance = mesh.trace_distance;
	if (geometry.probes_valid && lights == geometry.lights)
	{
		return true;
	}
	geometry.used = true;
	used_this_frame_ = true;
	const auto inputs = { geometry.rays, geometry.hits, mesh.vertices };
	const auto surface_inputs = { mesh.triangles, geometry.shadow_hits, geometry.sun_shadow_hits, mesh.materials, mesh.surface_vertices };
	const auto update = [&](IPipelineState& pipeline, IBuffer& output, bool shadow_pass, bool trace_sun)
	{
		const SoftwareGiLightingConstants constants{ lights, geometry.rays_per_probe, ray_count, trace_sun ? 1u : 0u };
		const char* label = shadow_pass ? "Software GI shadow rays" : "Software GI probe lighting";
		ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, label);
		transition(commands, inputs, EResourceState::kCommon, EResourceState::kShaderResource);
		transition(commands, { &output }, EResourceState::kCommon, EResourceState::kUnorderedAccess);
		commands.setPipelineState(pipeline);
		if (shadow_pass)
		{
			commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(geometry.rays), DescriptorResource::bufferSRV(geometry.hits),
				DescriptorResource::bufferSRV(mesh.vertices), DescriptorResource::bufferUAV(&output) });
		}
		else
		{
			transition(commands, surface_inputs, EResourceState::kCommon, EResourceState::kShaderResource);
			commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(geometry.rays), DescriptorResource::bufferSRV(geometry.hits),
				DescriptorResource::bufferSRV(mesh.vertices), DescriptorResource::bufferSRV(mesh.triangles),
				DescriptorResource::bufferSRV(geometry.shadow_hits), DescriptorResource::bufferSRV(geometry.sun_shadow_hits),
				DescriptorResource::bufferSRV(mesh.materials), DescriptorResource::bufferSRV(mesh.surface_vertices),
				DescriptorResource::bufferUAV(&output) });
			commands.setDescriptorSet(2, mesh.textures);
		}
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.dispatch(shadow_pass ? (ray_count + 63) / 64 : (kProbeCount + 31) / 32, 1, 1);
		const bool recorded = !commands.hasDescriptorBindingFailure();
		if (!shadow_pass)
		{
			transition(commands, surface_inputs, EResourceState::kShaderResource, EResourceState::kCommon);
		}
		transition(commands, { &output }, EResourceState::kUnorderedAccess, EResourceState::kCommon);
		transition(commands, inputs, EResourceState::kShaderResource, EResourceState::kCommon);
		device_.submitCommandList(commands);
		return recorded;
	};

	const auto trace_shadows = [&](IBuffer& hits, bool trace_sun)
	{
		if (!update(shadow_rays_pipeline_, *geometry.shadow_rays, true, trace_sun))
		{
			return false;
		}
		ICommandList& trace = device_.acquireCommandList(ECommandListType::kDirect, "Software GI shadow hits");
		const auto trace_buffers = { mesh.bvh, geometry.shadow_rays, &hits, geometry.trace_scratch };
		transition(trace, trace_buffers, EResourceState::kCommon, EResourceState::kUnorderedAccess);
		const auto stage = trace_sun ? ERayTraceStage::kProbeSun : ERayTraceStage::kProbePoint;
		const bool traced = ray_scene_.tracer().trace(trace, *mesh.bvh, *geometry.shadow_rays, hits,
			*geometry.trace_scratch, ray_count, false, stage);
		transition(trace, trace_buffers, EResourceState::kUnorderedAccess, EResourceState::kCommon);
		device_.submitCommandList(trace);
		return traced;
	};
	geometry.probes_valid = false;
	if ((lights.point_shadows && !trace_shadows(*geometry.shadow_hits, false)) ||
		(lights.sun_shadows && !trace_shadows(*geometry.sun_shadow_hits, true)))
	{
		return false;
	}

	geometry.probes_valid = update(reduce_pipeline_, *geometry.probes, false, false);
	geometry.lights = lights;
	return geometry.probes_valid;
}


}  // namespace render
