#include "softwaregipass.hpp"
#include "softwaregipixeltrace.hpp"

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
#include <numeric>


namespace render {

namespace {

constexpr uint32_t kGridSize = 6;
constexpr uint32_t kProbeCount = kGridSize * kGridSize * kGridSize;
constexpr uint32_t kMaxTriangles = 250000;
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


struct SoftwareGiPass::Geometry : ProbeBuffers
{
	using ProbeBuffers::ProbeBuffers;

	struct Mesh : ProbeBuffers
	{
		using ProbeBuffers::ProbeBuffers;

		IBuffer* vertices = nullptr;
		IBuffer* diffuse = nullptr;
		IBuffer* bvh = nullptr;
		math::Vector3 origin;
		math::Vector3 step;
		float trace_distance = 0.0f;
		uint64_t version = 0;
	};

	// Budget changes retain the BLAS and material buffers until every batch using them is retired.
	std::shared_ptr<Mesh> mesh;
	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;
	IBuffer* trace_scratch = nullptr;
	IBuffer* shadow_rays = nullptr;
	IBuffer* shadow_hits = nullptr;
	IBuffer* probes = nullptr;
	SoftwareGiLight light{};
	uint32_t rays_per_probe = 0;
	uint64_t fence = 0;
	bool used = false;
	bool probes_valid = false;
};


std::unique_ptr<SoftwareGiPass> SoftwareGiPass::create(IRenderDevice& device, IPipelineStateManager& pipeline_states)
{
	auto tracer = D3D12RadeonRays::create(device);
	if (!tracer)
	{
		LOG_WARNING("Software GI", "Radeon Rays unavailable. Build the runtime with engine/third_party/radeonrays/build.ps1.");
		return nullptr;
	}

	ComputePipelineDesc update{};
	update.shader_state.shader_name = "gi/software_gi_update";
	update.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 5 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	update.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(SoftwareGiLight) / sizeof(uint32_t));
	IPipelineState* reduce = pipeline_states.createPipelineState(update);
	update.shader_state.addDefine(L"SOFTWARE_GI_SHADOW_RAYS", L"1");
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
		new SoftwareGiPass(device, std::move(tracer), *shadow_rays, *reduce, *resolve_state, *composite, *probe_view_state));
}


bool SoftwareGiPass::prepare(std::span<const StaticMeshDraw> draws, uint64_t geometry_version, const scene::PointLight& light,
	uint32_t rays_per_probe, bool trace_pixels)
{
	PROFILE_CPU("Software GI");
	if ((!geometry_ || geometry_->mesh->version != geometry_version) && !buildGeometry(draws, geometry_version))
	{
		return false;
	}
	if (trace_pixels)
	{
		if (!pixel_trace_initialized_)
		{
			pixel_trace_ = SoftwareGiPixelTrace::create(device_, *tracer_, composite_pipeline_);
			pixel_trace_initialized_ = true;
		}
		return pixel_trace_ != nullptr;
	}
	if (std::ranges::find(kSoftwareGiRayBudgets, rays_per_probe) == std::end(kSoftwareGiRayBudgets))
	{
		rays_per_probe = kSoftwareGiDefaultRaysPerProbe;
	}
	return (geometry_->rays_per_probe == rays_per_probe || traceProbes(rays_per_probe)) && updateProbes(light);
}


const ITexture* SoftwareGiPass::resolve(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture* composite_target,
	bool show_probes, const scene::PointLight* pixel_light, const RenderPassSettings& settings)
{
	const uint32_t width = receivers.depth.getWidth();
	const uint32_t height = receivers.depth.getHeight();
	if (!indirect_ || indirect_->getWidth() != width || indirect_->getHeight() != height)
	{
		if (indirect_ && last_use_ != 0)
		{
			device_.waitForDirectQueue(last_use_);
		}
		ITexture::Desc desc{};
		desc.width = width;
		desc.height = height;
		desc.format = kSceneLightingFormat;
		desc.render_target = true;
		FrameTargetResize resize(device_.getResourceManager());
		resize.allocate(indirect_, desc, "SoftwareGiIndirect");
		if (!resize.apply())
		{
			return nullptr;
		}
	}

	const auto& mesh = *geometry_->mesh;
	if (pixel_light)
	{
		geometry_->used = true;
		used_this_frame_ = true;
		const math::Vector3 gain = math::Vector3::max(pixel_light->color, math::Vector3{}) * pixel_light->intensity;
		const SoftwareGiLight light{ pixel_light->position, pixel_light->radius, gain, pixel_light->casts_shadows ? 1u : 0u, 1u, 0u };
		const SoftwareGiTraceGeometry trace_geometry{ *mesh.bvh, *mesh.vertices, *mesh.diffuse, mesh.trace_distance, mesh.version };
		return pixel_trace_->execute(camera, receivers, *indirect_, trace_geometry, light, settings, composite_target, last_use_)
			? indirect_ : nullptr;
	}

	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Software GI resolve");
	const ResolveConstants constants{ camera.buildInverseViewProjection(camera.getPosition()), mesh.origin, show_probes ? 1u : 0u, mesh.step };
	commands.transitionTexture(receivers.depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	commands.transitionTexture(*indirect_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	transition(commands, { geometry_->probes }, EResourceState::kCommon, EResourceState::kShaderResource);
	commands.setPipelineState(resolve_pipeline_);
	commands.setRenderTarget(*indirect_);
	commands.setFullscreenViewport(*indirect_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::textureSRV(&receivers.normal),
		DescriptorResource::textureSRV(&receivers.base_color), DescriptorResource::textureSRV(&receivers.material),
		DescriptorResource::textureSRV(&receivers.emissive), DescriptorResource::textureSRV(&receivers.specular),
		DescriptorResource::bufferSRV(geometry_->probes) });
	commands.setGraphicsRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	{
		PROFILE_GPU(commands, "Interpolate probes");
		commands.clearRenderTarget(*indirect_, 0.0f, 0.0f, 0.0f, 0.0f);
		commands.draw(3, 0);
	}
	if (show_probes && !commands.hasDescriptorBindingFailure())
	{
		PROFILE_GPU(commands, "Draw probe markers");
		const ProbeViewConstants marker_constants{ camera.getViewProjectionMatrix(), mesh.origin, 13.0f, mesh.step,
			1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height) };
		commands.setPipelineState(probe_view_pipeline_);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::bufferSRV(geometry_->probes) });
		commands.setGraphicsRoot32BitConstants(1, sizeof(marker_constants) / sizeof(uint32_t), &marker_constants);
		commands.drawInstanced(6, kProbeCount, 0, 0);
	}
	const bool resolved = !commands.hasDescriptorBindingFailure();
	transition(commands, { geometry_->probes }, EResourceState::kShaderResource, EResourceState::kCommon);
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
	geometry_->used = true;
	used_this_frame_ = true;
	return resolved ? indirect_ : nullptr;
}


void SoftwareGiPass::invalidatePixelHistory()
{
	if (pixel_trace_)
	{
		pixel_trace_->invalidateHistory();
	}
}


void SoftwareGiPass::recordSubmission(uint64_t fence)
{
	tracer_->recordSubmission(fence);
	if (fence != 0)
	{
		const auto mark_use = [fence](Geometry& geometry)
		{
			if (geometry.used)
			{
				geometry.fence = fence;
				geometry.used = false;
			}
		};
		if (geometry_)
		{
			mark_use(*geometry_);
		}
		for (const auto& geometry : retired_)
		{
			mark_use(*geometry);
		}
		if (used_this_frame_)
		{
			last_use_ = fence;
			used_this_frame_ = false;
		}
	}
	std::erase_if(retired_, [this](const auto& geometry)
	{
		return !geometry->used && (geometry->fence == 0 || device_.isDirectQueueComplete(geometry->fence));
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
}


SoftwareGiPass::SoftwareGiPass(IRenderDevice& device, std::unique_ptr<D3D12RadeonRays> tracer, IPipelineState& shadow_rays,
	IPipelineState& reduce, IPipelineState& resolve, IPipelineState& composite, IPipelineState& probe_view)
	: device_(device)
	, tracer_(std::move(tracer))
	, shadow_rays_pipeline_(shadow_rays)
	, reduce_pipeline_(reduce)
	, resolve_pipeline_(resolve)
	, composite_pipeline_(composite)
	, probe_view_pipeline_(probe_view)
{
}


bool SoftwareGiPass::buildGeometry(std::span<const StaticMeshDraw> draws, uint64_t geometry_version)
{
	PROFILE_CPU("Software GI geometry");
	std::vector<math::Vector3> vertices;
	std::vector<math::Vector3> diffuse;
	math::AABB bounds;
	for (const StaticMeshDraw& draw : draws)
	{
		if (!draw.mesh.source_geometry || draw.mesh.alpha_mode != asset::EAlphaMode::kOpaque)
		{
			continue;
		}
		const auto& mesh = *draw.mesh.source_geometry;
		if (mesh.indices.size() / 3 > kMaxTriangles - diffuse.size())
		{
			return false;
		}
		const MaterialConstants& material = draw.mesh.material;
		const float diffuse_weight = (1.0f - std::clamp(material.metallic_factor, 0.0f, 1.0f)) * 0.96f;
		const float* color = material.base_color_factor;
		const math::Vector3 reflectance = math::Vector3{ color[0], color[1], color[2] } * diffuse_weight;
		for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
		{
			std::array<math::Vector3, 3> triangle;
			for (uint32_t corner = 0; corner < 3; ++corner)
			{
				const uint32_t order = draw.mirrored && corner != 0 ? 3 - corner : corner;
				const uint32_t index = mesh.indices[i + order];
				if (index >= mesh.vertices.size())
				{
					return false;
				}
				const float* position = mesh.vertices[index].position;
				const math::Vector4 world = draw.world * math::Vector4{ position[0], position[1], position[2], 1.0f };
				const math::Vector3 point{ world.x, world.y, world.z };
				if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z))
				{
					return false;
				}
				triangle[corner] = point;
			}
			const float area_squared = (triangle[1] - triangle[0]).cross(triangle[2] - triangle[0]).lengthSq();
			if (!std::isfinite(area_squared) || area_squared <= 1e-20f)
			{
				continue;
			}
			for (const auto& point : triangle)
			{
				vertices.push_back(point);
				bounds.expand(point);
			}
			diffuse.push_back(reflectance);
		}
	}

	const math::Vector3 extent = bounds.size();
	if (diffuse.size() < 2 || extent.x <= 0.01f || extent.y <= 0.01f || extent.z <= 0.01f)
	{
		return false;
	}

	auto next = std::make_unique<Geometry>(device_.getResourceManager());
	next->mesh = std::make_shared<Geometry::Mesh>(device_.getResourceManager());
	auto& mesh = *next->mesh;
	mesh.version = geometry_version;
	mesh.step = extent * (1.0f / kGridSize);
	mesh.origin = bounds.min + mesh.step * 0.5f;
	mesh.trace_distance = std::sqrt(extent.lengthSq());

	const uint32_t vertex_count = static_cast<uint32_t>(vertices.size());
	std::vector<uint32_t> indices(vertex_count);
	std::iota(indices.begin(), indices.end(), 0u);
	constexpr auto structured = EBufferUsage::kStructured;
	constexpr auto uav = EBufferUsage::kUnorderedAccess;
	mesh.vertices = mesh.allocate(vertices.size() * sizeof(vertices.front()), sizeof(math::Vector3), structured | uav, "SoftwareGiVertices");
	mesh.diffuse = mesh.allocate(diffuse.size() * sizeof(diffuse.front()), sizeof(math::Vector3), structured, "SoftwareGiDiffuse");
	IBuffer* index_buffer = mesh.allocate(indices.size() * sizeof(uint32_t), sizeof(uint32_t), structured | uav, "SoftwareGiIndices");
	size_t bvh_size = 0;
	size_t build_scratch_size = 0;
	if (!mesh.vertices || !mesh.diffuse || !index_buffer ||
		!tracer_->getBuildSizes(*mesh.vertices, *index_buffer, vertex_count, bvh_size, build_scratch_size))
	{
		return false;
	}
	mesh.bvh = mesh.allocate(bvh_size, 4, uav, "SoftwareGiBvh");
	IBuffer* build_scratch = mesh.allocate(build_scratch_size, 4, uav, "SoftwareGiBuildScratch");
	if (!mesh.bvh || !build_scratch)
	{
		return false;
	}

	ICommandList& build = device_.acquireCommandList(ECommandListType::kDirect, "Software GI build BVH");
	const bool uploaded = build.uploadBuffer(*mesh.vertices, vertices.data(), vertices.size() * sizeof(vertices.front())) &&
		build.uploadBuffer(*mesh.diffuse, diffuse.data(), diffuse.size() * sizeof(diffuse.front())) &&
		build.uploadBuffer(*index_buffer, indices.data(), indices.size() * sizeof(indices.front()));
	bool built = false;
	if (uploaded)
	{
		transition(build, { mesh.vertices, index_buffer }, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
		transition(build, { mesh.bvh, build_scratch }, EResourceState::kCommon, EResourceState::kUnorderedAccess);
		built = tracer_->build(build, *mesh.vertices, *index_buffer, vertex_count, *mesh.bvh, *build_scratch);
		transition(build, { mesh.vertices, index_buffer, mesh.bvh, build_scratch }, EResourceState::kUnorderedAccess, EResourceState::kCommon);
		transition(build, { mesh.diffuse }, EResourceState::kShaderResource, EResourceState::kCommon);
	}
	device_.submitCommandList(build);
	next->used = true;
	used_this_frame_ = true;
	if (!built)
	{
		retired_.push_back(std::move(next));
		return false;
	}

	if (geometry_)
	{
		retired_.push_back(std::move(geometry_));
	}
	geometry_ = std::move(next);
	LOG_INFO("Software GI", "Built Radeon Rays geometry with {} triangles.", diffuse.size());
	return true;
}


bool SoftwareGiPass::traceProbes(uint32_t rays_per_probe)
{
	PROFILE_CPU("Software GI probe rays");
	auto next = std::make_unique<Geometry>(device_.getResourceManager());
	next->mesh = geometry_->mesh;
	next->rays_per_probe = rays_per_probe;
	const auto& mesh = *next->mesh;
	const uint32_t ray_count = kProbeCount * rays_per_probe;
	std::vector<ProbeRay> rays;
	rays.reserve(ray_count);
	for (uint32_t probe = 0; probe < kProbeCount; ++probe)
	{
		const math::Vector3 grid_index{ float(probe % kGridSize), float(probe / kGridSize % kGridSize), float(probe / (kGridSize * kGridSize)) };
		const math::Vector3 origin = mesh.origin + math::Vector3{
			mesh.step.x * grid_index.x, mesh.step.y * grid_index.y, mesh.step.z * grid_index.z };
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
	next->trace_scratch = next->allocate(tracer_->getTraceScratchSize(ray_count), 4, uav, "SoftwareGiTraceScratch");
	next->shadow_rays = next->allocate(ray_count * kRayStride, kRayStride, structured | uav, "SoftwareGiShadowRays");
	next->shadow_hits = next->allocate(ray_count * sizeof(uint32_t), sizeof(uint32_t), structured | uav, "SoftwareGiShadowHits");
	next->probes = next->allocate(kProbeCount * kProbeStride, kProbeStride, structured | uav, "SoftwareGiProbes");
	if (!next->rays || !next->hits || !next->trace_scratch || !next->shadow_rays || !next->shadow_hits || !next->probes)
	{
		return false;
	}

	ICommandList& trace = device_.acquireCommandList(ECommandListType::kDirect, "Software GI closest hits");
	bool traced = false;
	if (trace.uploadBuffer(*next->rays, rays.data(), rays.size() * sizeof(ProbeRay)))
	{
		transition(trace, { next->rays }, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
		transition(trace, { mesh.bvh, next->hits, next->trace_scratch }, EResourceState::kCommon, EResourceState::kUnorderedAccess);
		traced = tracer_->trace(trace, *mesh.bvh, *next->rays, *next->hits, *next->trace_scratch, ray_count, true);
		transition(trace, { mesh.bvh, next->rays, next->hits, next->trace_scratch }, EResourceState::kUnorderedAccess, EResourceState::kCommon);
	}
	device_.submitCommandList(trace);
	next->used = true;
	used_this_frame_ = true;
	if (!traced)
	{
		retired_.push_back(std::move(next));
		return false;
	}

	retired_.push_back(std::move(geometry_));
	geometry_ = std::move(next);
	LOG_INFO("Software GI", "Traced {} probes with {} rays each.", kProbeCount, rays_per_probe);
	return true;
}


bool SoftwareGiPass::updateProbes(const scene::PointLight& light)
{
	auto& geometry = *geometry_;
	const auto& mesh = *geometry.mesh;
	const uint32_t ray_count = kProbeCount * geometry.rays_per_probe;
	const math::Vector3 light_gain = math::Vector3::max(light.color, math::Vector3{}) * light.intensity;
	const SoftwareGiLight constants{
		light.position, light.radius, light_gain, light.casts_shadows ? 1u : 0u, geometry.rays_per_probe, ray_count
	};
	if (geometry.probes_valid && constants == geometry.light)
	{
		return true;
	}
	geometry.used = true;
	used_this_frame_ = true;
	const auto inputs = { geometry.rays, geometry.hits, mesh.vertices, mesh.diffuse };
	const auto update = [&](IPipelineState& pipeline, IBuffer& output, bool shadow_pass)
	{
		const char* label = shadow_pass ? "Software GI shadow rays" : "Software GI probe lighting";
		ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, label);
		transition(commands, inputs, EResourceState::kCommon, EResourceState::kShaderResource);
		transition(commands, { geometry.shadow_hits }, EResourceState::kCommon, EResourceState::kShaderResource);
		transition(commands, { &output }, EResourceState::kCommon, EResourceState::kUnorderedAccess);
		commands.setPipelineState(pipeline);
		commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(geometry.rays), DescriptorResource::bufferSRV(geometry.hits),
			DescriptorResource::bufferSRV(mesh.vertices), DescriptorResource::bufferSRV(mesh.diffuse),
			DescriptorResource::bufferSRV(geometry.shadow_hits), DescriptorResource::bufferUAV(&output) });
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.dispatch(shadow_pass ? (ray_count + 63) / 64 : (kProbeCount + 31) / 32, 1, 1);
		const bool recorded = !commands.hasDescriptorBindingFailure();
		transition(commands, { &output }, EResourceState::kUnorderedAccess, EResourceState::kCommon);
		transition(commands, { geometry.shadow_hits }, EResourceState::kShaderResource, EResourceState::kCommon);
		transition(commands, inputs, EResourceState::kShaderResource, EResourceState::kCommon);
		device_.submitCommandList(commands);
		return recorded;
	};

	if (light.casts_shadows)
	{
		if (!update(shadow_rays_pipeline_, *geometry.shadow_rays, true))
		{
			return false;
		}
		ICommandList& trace = device_.acquireCommandList(ECommandListType::kDirect, "Software GI shadow hits");
		const auto trace_buffers = { mesh.bvh, geometry.shadow_rays, geometry.shadow_hits, geometry.trace_scratch };
		transition(trace, trace_buffers, EResourceState::kCommon, EResourceState::kUnorderedAccess);
		const bool traced = tracer_->trace(trace, *mesh.bvh, *geometry.shadow_rays, *geometry.shadow_hits, *geometry.trace_scratch,
			ray_count, false);
		transition(trace, trace_buffers, EResourceState::kUnorderedAccess, EResourceState::kCommon);
		device_.submitCommandList(trace);
		if (!traced)
		{
			return false;
		}
	}

	geometry.probes_valid = update(reduce_pipeline_, *geometry.probes, false);
	geometry.light = constants;
	return geometry.probes_valid;
}


}  // namespace render
