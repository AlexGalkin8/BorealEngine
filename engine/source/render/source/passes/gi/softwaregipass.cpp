#include "softwaregipass.hpp"
#include "hitlightingcache.hpp"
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
constexpr uint32_t kHitStride = 16;
constexpr uint32_t kAnyHitStride = sizeof(uint32_t);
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

struct SoftwareGiBuffers
{
	explicit SoftwareGiBuffers(GpuResourceManager& resource_manager)
		: resources(resource_manager)
	{
	}

	SoftwareGiBuffers(const SoftwareGiBuffers&) = delete;
	SoftwareGiBuffers& operator=(const SoftwareGiBuffers&) = delete;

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

	~SoftwareGiBuffers()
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


std::unique_ptr<SkyBounceCache> SkyBounceCache::create(GpuResourceManager& resources)
{
	auto cache = std::unique_ptr<SkyBounceCache>(new SkyBounceCache(resources));
	const auto allocate = [&](uint32_t stride, EBufferUsage usage, const char* name)
	{
		IBuffer* buffer = resources.createBuffer({ size_t{kCapacity} * stride, 0, stride, usage | EBufferUsage::kUnorderedAccess });
		if (buffer)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
		}
		return buffer;
	};
	cache->owners_ = allocate(sizeof(uint32_t), EBufferUsage::kTypedUint32, "SkyBounceCacheOwners");
	cache->keys_ = allocate(5 * sizeof(uint32_t), EBufferUsage::kStructured, "SkyBounceCacheKeys");
	cache->lighting_ = allocate(4 * sizeof(float), EBufferUsage::kStructured, "SkyBounceCacheLighting");
	return cache->owners_ && cache->keys_ && cache->lighting_ ? std::move(cache) : nullptr;
}


bool SkyBounceCache::beginBatch(ICommandList& commands, const ITexture& environment, bool terminal)
{
	using State = EResourceState;
	if (environment_ != &environment || terminal_ != terminal)
	{
		// A different environment or sample count requires a fresh set of representatives.
		batch_ = 0;
		environment_ = &environment;
		terminal_ = terminal;
	}
	if (batch_ == 0)
	{
		commands.transitionBuffer(*owners_, State::kCommon, State::kUnorderedAccess);
		const bool cleared = commands.clearBufferUavUint(*owners_, 0);
		commands.transitionBuffer(*owners_, State::kUnorderedAccess, State::kCommon);
		if (!cleared)
		{
			return false;
		}
	}
	++batch_;
	return true;
}


SkyBounceCache::~SkyBounceCache()
{
	for (IBuffer* buffer : { owners_, keys_, lighting_ })
	{
		if (buffer)
		{
			resources_.releaseBuffer(*buffer);
		}
	}
}


struct SoftwareGiPass::ProbeState : SoftwareGiBuffers
{
	using SoftwareGiBuffers::SoftwareGiBuffers;

	uint64_t version = 0;
	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;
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


struct SoftwareGiPass::PrimaryBuffers : SoftwareGiBuffers
{
	using SoftwareGiBuffers::SoftwareGiBuffers;

	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;
	uint32_t capacity = 0;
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

	ComputePipelineDesc shadow{};
	shadow.shader_state.shader_name = update.shader_state.shader_name;
	shadow.shader_state.addDefine(L"SOFTWARE_GI_SHADOW_RAYS", L"1");
	shadow.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	shadow.resource_layout_state[1] = update.resource_layout_state[1];
	IPipelineState* shadow_rays = pipeline_states.createPipelineState(shadow);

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


bool SoftwareGiPass::prepareScene(std::span<const StaticMeshDraw> draws, uint64_t geometry_version, uint64_t mesh_snapshot,
	ERayTracingGeometryLod lod)
{
	const uint64_t previous_version = ray_scene_.geometry().version;
	if (!ray_scene_.prepare(draws, geometry_version, lod, &white_texture_, mesh_snapshot))
	{
		return false;
	}
	if (previous_version != ray_scene_.geometry().version)
	{
		invalidatePixelHistory();
		invalidateSpecularHistory();
	}
	return true;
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
	SoftwareGiLights lights, const SoftwareGiSky& sky, const RenderPassSettings& settings, const SharedPrimaryRays& primary)
{
	PROFILE_CPU("Indirect Specular");
	if (!prepareSpecular() || !ensureOutput(specular_, receivers.depth, "SoftwareSpecularRadiance"))
	{
		return nullptr;
	}
	return resolvePixels(*specular_trace_, camera, receivers, *specular_, lights, sky, settings, primary, nullptr);
}


bool SoftwareGiPass::prepareSpecular()
{
	if (!specular_trace_initialized_)
	{
		specular_trace_ = SoftwareGiPixelTrace::create(device_, ray_scene_.tracer(), composite_pipeline_, true);
		specular_trace_initialized_ = true;
	}
	return specular_trace_ != nullptr;
}


bool SoftwareGiPass::prepareTraceBuffers(std::unique_ptr<PrimaryBuffers>& buffers, uint32_t ray_count, bool closest_hit,
	const char* ray_name, const char* hit_name)
{
	if (buffers && buffers->capacity >= ray_count)
	{
		return true;
	}
	auto next = std::make_unique<PrimaryBuffers>(device_.getResourceManager());
	const auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	const uint32_t hit_stride = closest_hit ? kHitStride : kAnyHitStride;
	next->rays = next->allocate(size_t{ray_count} * kRayStride, kRayStride, usage, ray_name);
	next->hits = next->allocate(size_t{ray_count} * hit_stride, hit_stride, usage, hit_name);
	if (!next->rays || !next->hits)
	{
		return false;
	}
	if (buffers && last_use_ != 0)
	{
		device_.waitForDirectQueue(last_use_);
	}
	next->capacity = ray_count;
	buffers = std::move(next);
	return true;
}


SoftwareGiTraceGeometry SoftwareGiPass::getTraceGeometry() const
{
	const auto& mesh = ray_scene_.geometry();
	return {
		*mesh.bvh, *mesh.vertices, *mesh.triangles, *mesh.materials, *mesh.surface_vertices, mesh.textures, mesh.trace_distance, mesh.version, mesh.bounds
	};
}


SkyBounceCache* SoftwareGiPass::getSkyBounceCache(const SoftwareGiSky& sky, const RenderPassSettings& settings)
{
	if (!settings.software_gi_sky_bounce_cache || !sky.active())
	{
		return nullptr;
	}
	if (!sky_bounce_cache_)
	{
		sky_bounce_cache_ = SkyBounceCache::create(device_.getResourceManager());
	}
	return sky_bounce_cache_.get();
}


PairedPrimaryRays SoftwareGiPass::preparePairedPrimary(const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	SoftwareGiLights lights, const SoftwareGiSky& diffuse_sky, const SoftwareGiSky& specular_sky,
	const RenderPassSettings& settings, bool share_with_sky)
{
	if (!pixel_trace_ || !prepareSpecular())
	{
		return {};
	}
	const uint32_t width = receivers.depth.getWidth();
	const uint32_t height = receivers.depth.getHeight();
	const auto [diffuse_width, diffuse_height] = getSoftwareGiPixelTraceSize(width, height, settings.software_gi_pixel_resolution);
	const auto [specular_width, specular_height] = getSoftwareGiPixelTraceSize(width, height, settings.software_specular_resolution);
	const uint32_t shared_samples = share_with_sky ?
		std::clamp(settings.software_gi_rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel) : 1u;
	const uint32_t diffuse_count = diffuse_width * diffuse_height * shared_samples;
	const uint32_t specular_count = specular_width * specular_height;
	if (diffuse_count == 0 || specular_count == 0 ||
		!prepareTraceBuffers(primary_buffers_, diffuse_count + specular_count, true, "PairedPrimaryRays", "PairedPrimaryHits"))
	{
		return {};
	}
	auto& buffers = *primary_buffers_;
	PairedPrimaryRays batch{
		{ buffers.rays, buffers.hits, 0, diffuse_count, share_with_sky },
		{ buffers.rays, buffers.hits, diffuse_count, specular_count }
	};
	const auto geometry = getTraceGeometry();
	lights.sun_trace_distance = geometry.distance;
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Indirect Diffuse + Specular/Paired Primary");
	const bool specular_ready = specular_trace_->preparePrimary(commands, camera, receivers, geometry, lights, specular_sky,
		settings, batch.specular, last_use_, getSkyBounceCache(specular_sky, settings));
	bool success = specular_ready;
	if (success && !share_with_sky)
	{
		const SoftwareGiLights diffuse_lights = diffuse_sky.isolate ? SoftwareGiLights{} : lights;
		success = pixel_trace_->preparePrimary(commands, camera, receivers, geometry, diffuse_lights, diffuse_sky,
			settings, batch.diffuse, last_use_, getSkyBounceCache(diffuse_sky, settings));
		if (success)
		{
			PROFILE_GPU(commands, "Trace paired closest hits");
			using State = EResourceState;
			const auto resources = { buffers.rays, buffers.hits, &geometry.bvh };
			transition(commands, resources, State::kCommon, State::kUnorderedAccess);
			success = ray_scene_.tracer().trace(commands, geometry.bvh, *buffers.rays, *buffers.hits, batch.rayCount(),
				true, ERayTraceStage::kGiPrimary, specular_count);
			transition(commands, resources, State::kUnorderedAccess, State::kCommon);
		}
	}
	device_.submitCommandList(commands);
	used_this_frame_ = true;
	return success ? batch : PairedPrimaryRays{};
}


void SoftwareGiPass::preparePairedSecondary(const SoftwareGiReceivers& receivers, SoftwareGiLights lights, const SoftwareGiSky& diffuse_sky,
	const SoftwareGiSky& specular_sky, const RenderPassSettings& settings, SharedPrimaryRays& diffuse, SharedPrimaryRays& specular)
{
	const bool reproject = settings.software_gi_reproject_hits && diffuse.screen_hits && receivers.diffuse_screen_source && receivers.geometric_normal;
	const bool cache = settings.software_gi_hit_lighting_cache && settings.software_gi_diffuse_bounces == 1 &&
		(specular_sky == diffuse_sky) && !diffuse_sky.isolate && (settings.software_gi_merge_sky_bounces || !diffuse_sky.active());
	if (!diffuse || !specular || (!settings.pair_gi_specular_bounces && !settings.pair_gi_specular_shadows) ||
		reproject || cache)
	{
		return;
	}
	const auto [width, height] = getSoftwareGiPixelTraceSize(receivers.depth.getWidth(), receivers.depth.getHeight(),
		settings.software_gi_pixel_resolution);
	const uint32_t pixels = width * height;
	constexpr uint32_t kMaxBatch = kSoftwareGiMaxTraceWidth * kSoftwareGiMaxTraceHeight;
	if (pixels == 0)
	{
		return;
	}
	const uint32_t diffuse_count = pixels * std::min(diffuse.ray_count / pixels, kMaxBatch / pixels);
	const uint32_t specular_count = specular.ray_count;
	if (diffuse_count == 0 || specular_count == 0)
	{
		return;
	}
	const auto geometry = getTraceGeometry();
	lights.sun_trace_distance = geometry.distance;
	const uint32_t total = diffuse_count + specular_count;
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Indirect Diffuse + Specular/Paired Secondary");
	using State = EResourceState;
	const auto pair = [&](std::unique_ptr<PrimaryBuffers>& storage, SharedRayRange& diffuse_output, SharedRayRange& specular_output,
		bool closest, ERayTraceStage diffuse_stage, ERayTraceStage specular_stage, const char* ray_name, const char* hit_name,
		[[maybe_unused]] const char* label, const auto& generate)
	{
		if (!prepareTraceBuffers(storage, total, closest, ray_name, hit_name))
		{
			return;
		}
		const SharedRayRange a{ storage->rays, storage->hits, 0, diffuse_count };
		const SharedRayRange b{ storage->rays, storage->hits, diffuse_count, specular_count };
		if (!generate(*pixel_trace_, diffuse, a, diffuse_sky) || !generate(*specular_trace_, specular, b, specular_sky))
		{
			return;
		}
		PROFILE_GPU(commands, label);
		const auto resources = { storage->rays, storage->hits, &geometry.bvh };
		transition(commands, resources, State::kCommon, State::kUnorderedAccess);
		const bool traced = ray_scene_.tracer().trace(commands, geometry.bvh, *storage->rays, *storage->hits, total,
			closest, diffuse_stage, specular_count, 0, specular_stage);
		transition(commands, resources, State::kUnorderedAccess, State::kCommon);
		if (traced)
		{
			diffuse_output = a;
			specular_output = b;
		}
	};
	const bool terminal_sky_cache = settings.software_gi_sky_bounce_cache &&
		(specular_sky.active() || (diffuse_sky.active() && settings.software_gi_merge_sky_bounces && settings.software_gi_diffuse_bounces == 1));
	if (settings.pair_gi_specular_bounces && !terminal_sky_cache)
	{
		pair(paired_bounce_buffers_, diffuse.bounce, specular.bounce, true, ERayTraceStage::kGiBounce, ERayTraceStage::kSpecularBounce,
			"PairedBounceRays", "PairedBounceHits", "Trace paired diffuse bounces",
			[&](SoftwareGiPixelTrace& trace, const SharedPrimaryRays& primary, const SharedRayRange& output, const SoftwareGiSky& sky)
			{
				return trace.prepareFirstBounce(commands, receivers, geometry, sky.isolate ? SoftwareGiLights{} : lights, sky, settings,
					primary, output, last_use_, getSkyBounceCache(sky, settings));
			});
	}
	if (settings.pair_gi_specular_shadows && !diffuse_sky.isolate)
	{
		const auto generate = [&](bool sun)
		{
			return [&, sun](SoftwareGiPixelTrace& trace, const SharedPrimaryRays& primary, const SharedRayRange& output, const SoftwareGiSky&)
			{
				const SharedRayRange input{ primary.rays, primary.hits, primary.first_ray, output.ray_count };
				return trace.generateShadowRays(commands, geometry, lights, input, output, sun);
			};
		};
		if (lights.sun_shadows && !settings.software_gi_sun_csm)
		{
			pair(paired_sun_buffers_, diffuse.sun, specular.sun, false, ERayTraceStage::kGiSun, ERayTraceStage::kSpecularSun,
				"PairedSunRays", "PairedSunHits", "Trace paired sun shadows", generate(true));
		}
		if (lights.point_shadows)
		{
			pair(paired_point_buffers_, diffuse.point, specular.point, false, ERayTraceStage::kGiPoint, ERayTraceStage::kSpecularPoint,
				"PairedPointRays", "PairedPointHits", "Trace paired point shadows", generate(false));
		}
	}
	device_.submitCommandList(commands);
	used_this_frame_ = true;
}


const ITexture* SoftwareGiPass::resolvePixels(SoftwareGiPixelTrace& trace, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	ITexture& output, SoftwareGiLights lights, const SoftwareGiSky& sky, const RenderPassSettings& settings,
	const SharedPrimaryRays& primary, ITexture* composite_target)
{
	const auto geometry = getTraceGeometry();
	lights.sun_trace_distance = geometry.distance;
	used_this_frame_ = true;
	SkyBounceCache* sky_cache = getSkyBounceCache(sky, settings);
	const bool diffuse = &trace == pixel_trace_.get();
	HitLightingCache* hit_cache = nullptr;
	if (diffuse)
	{
		hit_lighting_cache_ready_ = false;
		if (settings.software_gi_hit_lighting_cache && settings.software_specular_reflections && !sky.isolate &&
			settings.software_gi_diffuse_bounces == 1 && (settings.software_gi_merge_sky_bounces || !sky.active()))
		{
			if (!hit_lighting_cache_)
			{
				hit_lighting_cache_ = HitLightingCache::create(device_);
			}
			hit_cache = hit_lighting_cache_.get();
		}
	}
	else if (settings.software_gi_hit_lighting_cache && hit_lighting_cache_ready_ && lights == cached_hit_lights_ &&
		sky == cached_hit_sky_ && geometry.version == cached_hit_geometry_version_)
	{
		hit_cache = hit_lighting_cache_.get();
	}
	const bool success = trace.execute(camera, receivers, output, geometry, lights, sky, settings, primary, composite_target, last_use_,
		sky_cache, hit_cache);
	if (diffuse && success && hit_cache && trace.usedHitCache())
	{
		cached_hit_lights_ = lights;
		cached_hit_sky_ = sky;
		cached_hit_geometry_version_ = geometry.version;
		hit_lighting_cache_ready_ = true;
	}
	return success ? &output : nullptr;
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


bool SoftwareGiPass::usedScreenTrace() const
{
	return pixel_trace_ && pixel_trace_->usedScreenTrace();
}


void SoftwareGiPass::recordSubmission(uint64_t fence)
{
	hit_lighting_cache_ready_ = false;
	if (sky_bounce_cache_)
	{
		sky_bounce_cache_->finishFrame();
	}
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
	next->hits = next->allocate(size_t{ ray_count } * kHitStride, kHitStride, structured | uav, "SoftwareGiHits");
	next->shadow_rays = next->allocate(ray_count * kRayStride, kRayStride, structured | uav, "SoftwareGiShadowRays");
	next->shadow_hits = next->allocate(size_t{ ray_count } * kAnyHitStride, kAnyHitStride, structured | uav, "SoftwareGiShadowHits");
	next->sun_shadow_hits = next->allocate(size_t{ ray_count } * kAnyHitStride, kAnyHitStride, structured | uav, "SoftwareGiSunShadowHits");
	next->probes = next->allocate(kProbeCount * kProbeStride, kProbeStride, structured | uav, "SoftwareGiProbes");
	if (!next->rays || !next->hits || !next->shadow_rays || !next->shadow_hits || !next->sun_shadow_hits || !next->probes)
	{
		return false;
	}

	ICommandList& trace = device_.acquireCommandList(ECommandListType::kDirect, "Software GI closest hits");
	bool traced = false;
	if (trace.uploadBuffer(*next->rays, rays.data(), rays.size() * sizeof(ProbeRay)))
	{
		transition(trace, { next->rays }, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
		transition(trace, { mesh.bvh, next->hits }, EResourceState::kCommon, EResourceState::kUnorderedAccess);
		traced = ray_scene_.tracer().trace(trace, *mesh.bvh, *next->rays, *next->hits, ray_count, true, ERayTraceStage::kProbePrimary);
		transition(trace, { mesh.bvh, next->rays, next->hits }, EResourceState::kUnorderedAccess, EResourceState::kCommon);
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
		const auto trace_buffers = { mesh.bvh, geometry.shadow_rays, &hits };
		transition(trace, trace_buffers, EResourceState::kCommon, EResourceState::kUnorderedAccess);
		const auto stage = trace_sun ? ERayTraceStage::kProbeSun : ERayTraceStage::kProbePoint;
		const bool traced = ray_scene_.tracer().trace(trace, *mesh.bvh, *geometry.shadow_rays, hits, ray_count, false, stage);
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
