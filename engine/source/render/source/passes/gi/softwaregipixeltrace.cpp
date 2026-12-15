#include "softwaregipixeltrace.hpp"

#include "deferredrenderformats.hpp"
#include "nrddiffusedenoiser.hpp"
#include "interface/commandlist.h"
#include "interface/d3d12/d3d12radeonrays.hpp"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/render/debug/gpuprofiler.h>
#include <engine/core/utility/log.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>

#include <algorithm>


namespace render {

namespace {

struct FrameConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 view_projection;
	math::Matrix4x4 previous_view_projection;
	uint32_t width;
	uint32_t height;
	uint32_t sample_offset;
	uint32_t history_valid;
	float distance;
	uint32_t sample_count;
};

static_assert(sizeof(FrameConstants) == 54 * sizeof(uint32_t));

struct PixelLightingConstants
{
	SoftwareGiLightingConstants lighting;
	uint32_t pixel_count;
	uint32_t accumulate;
	uint32_t denoiser;
	float view_depth_offset;
	float view_depth_direction[3];
};

static_assert(sizeof(PixelLightingConstants) == 27 * sizeof(uint32_t));

struct ResolveConstants
{
	float near_plane;
	float far_plane;
	uint32_t reblur;
};

// A full-resolution sample fits in one batch. Higher sample counts reuse these ray buffers.
constexpr uint32_t kMaxBatchRays = kSoftwareGiMaxTraceWidth * kSoftwareGiMaxTraceHeight;

using State = EResourceState;

void transition(ICommandList& commands, std::initializer_list<IBuffer*> buffers, State from, State to)
{
	for (IBuffer* buffer : buffers)
	{
		commands.transitionBuffer(*buffer, from, to);
	}
}

}  // namespace


struct SoftwareGiPixelTrace::Buffers
{
	explicit Buffers(GpuResourceManager& resources)
		: resources(resources)
	{
	}

	IBuffer* allocateRayBuffer(uint32_t stride, const char* name)
	{
		return allocateBuffer(size_t{ray_capacity} * stride, stride, name);
	}

	IBuffer* allocateBuffer(size_t size, uint32_t stride, const char* name, bool raw = false)
	{
		const auto usage = EBufferUsage::kUnorderedAccess | (raw ? EBufferUsage(0) : EBufferUsage::kStructured);
		IBuffer* buffer = resources.createBuffer({ size, 0, stride, usage });
		if (buffer)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
		}
		return buffer;
	}

	ITexture* allocateTexture(const char* name)
	{
		ITexture::Desc desc{};
		desc.width = width;
		desc.height = height;
		desc.format = kSceneLightingFormat;
		desc.unordered_access = true;
		ITexture* texture = resources.createTexture(desc);
		if (texture)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*texture, name);
		}
		return texture;
	}

	~Buffers()
	{
		for (IBuffer* buffer : { rays, hits, shadow_rays, shadow_hits, sun_shadow_hits, scratch, radiance })
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
		for (ITexture* texture : { light[0], light[1], surface[0], surface[1] })
		{
			if (texture)
			{
				resources.releaseTexture(*texture);
			}
		}
	}

	GpuResourceManager& resources;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t ray_capacity = 0;
	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;
	IBuffer* shadow_rays = nullptr;
	IBuffer* shadow_hits = nullptr;
	IBuffer* sun_shadow_hits = nullptr;
	IBuffer* scratch = nullptr;
	IBuffer* radiance = nullptr;
	ITexture* light[2]{};
	ITexture* surface[2]{};
};


std::unique_ptr<SoftwareGiPixelTrace> SoftwareGiPixelTrace::create(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& composite)
{
	auto& pipeline_states = device.getPipelineStateManager();
	const auto compute = [&](const char* name, const wchar_t* define, uint32_t srv_count, uint32_t uav_count, uint32_t constants,
		bool material_textures = false)
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = name;
		if (define)
		{
			desc.shader_state.addDefine(define, L"1");
		}
		desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, srv_count }, DescriptorRange{ DescriptorType::kUAV, 0, uav_count } });
		desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, constants);
		if (material_textures)
		{
			desc.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
		}
		return pipeline_states.createPipelineState(desc);
	};
	constexpr uint32_t kFrameConstants = sizeof(FrameConstants) / sizeof(uint32_t);
	constexpr uint32_t kLightConstants = sizeof(SoftwareGiLightingConstants) / sizeof(uint32_t);
	auto* generate = compute("gi/software_gi_pixel_history", L"SOFTWARE_GI_GENERATE_RAYS", 2, 1, kFrameConstants);
	auto* shadow = compute("gi/software_gi_update", L"SOFTWARE_GI_SHADOW_RAYS", 3, 1, kLightConstants);
	auto* shade = compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, sizeof(PixelLightingConstants) / sizeof(uint32_t), true);
	auto* history = compute("gi/software_gi_pixel_history", nullptr, 5, 2, kFrameConstants);

	GraphicsPipelineDesc desc{};
	desc.shader_state.shader_name = "gi/software_gi_pixel_resolve";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 8 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ResolveConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	auto* resolve = pipeline_states.createPipelineState(desc);
	if (!generate || !shadow || !shade || !history || !resolve)
	{
		return nullptr;
	}
	return std::unique_ptr<SoftwareGiPixelTrace>(
		new SoftwareGiPixelTrace(device, tracer, *generate, *shadow, *shade, *history, *resolve, composite));
}


bool SoftwareGiPixelTrace::execute(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture& result,
	const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const RenderPassSettings& settings, ITexture* composite_target,
	uint64_t previous_fence)
{
	const auto [trace_width, trace_height] = getSoftwareGiPixelTraceSize(result.getWidth(), result.getHeight(),
		settings.software_gi_pixel_resolution);
	const uint32_t pixel_count = trace_width * trace_height;
	if (pixel_count == 0)
	{
		return false;
	}
	const uint32_t rays_per_pixel = std::clamp(settings.software_gi_rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel);
	const uint32_t rays_per_batch = std::min(rays_per_pixel, kMaxBatchRays / pixel_count);
	if (!resize(trace_width, trace_height, pixel_count * rays_per_batch, previous_fence))
	{
		return false;
	}
	if (previous_rays_per_pixel_ != rays_per_pixel)
	{
		invalidateHistory();
	}
	auto& buffers = *buffers_;
	const bool use_history = history_valid_ && previous_lights_ == lights && geometry_version_ == geometry.version;
	using Method = ESoftwareGiDenoiser;
	const auto denoiser = settings.software_gi_pixel_denoiser;
	const bool nrd_requested = denoiser == Method::kReblur || denoiser == Method::kRelax;
	auto& selected = nrd_[denoiser == Method::kRelax ? 1 : 0];
	if (nrd_requested && !selected.creation_attempted)
	{
		selected.creation_attempted = true;
		selected.nrd = NrdDiffuseDenoiser::create(device_, denoiser);
	}
	const bool try_nrd = nrd_requested && selected.nrd && selected.nrd->resize(trace_width, trace_height, previous_fence);
	FrameConstants frame{
		camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), previous_view_projection_,
		buffers.width, buffers.height, sample_offset_, use_history && previous_denoiser_ == Method::kTemporalBilateral ? 1u : 0u,
		geometry.distance, rays_per_pixel
	};
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "GI");

	const auto record_frame = [&](IPipelineState& pipeline, [[maybe_unused]] const char* label, std::initializer_list<DescriptorResource> descriptors,
		bool generate, uint32_t next)
	{
		PROFILE_GPU(commands, label);
		commands.transitionTexture(receivers.depth, State::kDepthWrite, State::kShaderResource);
		if (generate)
		{
			transition(commands, { buffers.rays }, State::kCommon, State::kUnorderedAccess);
		}
		else
		{
			transition(commands, { buffers.radiance }, State::kCommon, State::kShaderResource);
			commands.transitionTexture(*buffers.light[next], State::kShaderResource, State::kUnorderedAccess);
			commands.transitionTexture(*buffers.surface[next], State::kShaderResource, State::kUnorderedAccess);
		}
		commands.setPipelineState(pipeline);
		commands.setDescriptorSet(0, descriptors);
		commands.setComputeRoot32BitConstants(1, sizeof(frame) / sizeof(uint32_t), &frame);
		commands.dispatch((buffers.width + 7) / 8, (buffers.height + 7) / 8, 1);
		if (generate)
		{
			transition(commands, { buffers.rays }, State::kUnorderedAccess, State::kCommon);
		}
		else
		{
			transition(commands, { buffers.radiance }, State::kShaderResource, State::kCommon);
			commands.transitionTexture(*buffers.light[next], State::kUnorderedAccess, State::kShaderResource);
			commands.transitionTexture(*buffers.surface[next], State::kUnorderedAccess, State::kShaderResource);
		}
		commands.transitionTexture(receivers.depth, State::kShaderResource, State::kDepthWrite);
		return !commands.hasDescriptorBindingFailure();
	};

	const auto record_shading = [&](IPipelineState& pipeline, [[maybe_unused]] const char* label, IBuffer& output, uint32_t thread_count,
		const auto& constants, bool shade_hits)
	{
		PROFILE_GPU(commands, label);
		const auto inputs = { buffers.rays, buffers.hits, &geometry.vertices };
		const auto surface_inputs = { &geometry.triangles, buffers.shadow_hits, buffers.sun_shadow_hits,
			&geometry.materials, &geometry.surface_vertices };
		transition(commands, inputs, State::kCommon, State::kShaderResource);
		transition(commands, { &output }, State::kCommon, State::kUnorderedAccess);
		commands.setPipelineState(pipeline);
		if (shade_hits)
		{
			transition(commands, surface_inputs, State::kCommon, State::kShaderResource);
			commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(buffers.rays), DescriptorResource::bufferSRV(buffers.hits),
				DescriptorResource::bufferSRV(&geometry.vertices), DescriptorResource::bufferSRV(&geometry.triangles),
				DescriptorResource::bufferSRV(buffers.shadow_hits), DescriptorResource::bufferSRV(buffers.sun_shadow_hits),
				DescriptorResource::bufferSRV(&geometry.materials), DescriptorResource::bufferSRV(&geometry.surface_vertices),
				DescriptorResource::bufferUAV(&output) });
			commands.setDescriptorSet(2, geometry.textures);
		}
		else
		{
			commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(buffers.rays), DescriptorResource::bufferSRV(buffers.hits),
				DescriptorResource::bufferSRV(&geometry.vertices), DescriptorResource::bufferUAV(&output) });
		}
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.dispatch((thread_count + 63) / 64, 1, 1);
		if (shade_hits)
		{
			transition(commands, surface_inputs, State::kShaderResource, State::kCommon);
		}
		transition(commands, inputs, State::kShaderResource, State::kCommon);
		transition(commands, { &output }, State::kUnorderedAccess, State::kCommon);
		return !commands.hasDescriptorBindingFailure();
	};

	for (uint32_t first_sample = 0; first_sample < rays_per_pixel; first_sample += rays_per_batch)
	{
		frame.sample_count = std::min(rays_per_batch, rays_per_pixel - first_sample);
		frame.sample_offset = sample_offset_ + first_sample;
		const uint32_t ray_count = pixel_count * frame.sample_count;
		const auto trace_shadows = [&](IBuffer& hits, bool trace_sun)
		{
			const SoftwareGiLightingConstants constants{ lights, 0u, ray_count, trace_sun ? 1u : 0u };
			return record_shading(shadow_, "Generate shadow rays", *buffers.shadow_rays, ray_count, constants, false) &&
				trace(commands, geometry.bvh, *buffers.shadow_rays, hits, ray_count, false);
		};
		const bool traced = record_frame(generate_, "Generate rays", { DescriptorResource::textureSRV(&receivers.depth),
			DescriptorResource::textureSRV(&receivers.normal), DescriptorResource::bufferUAV(buffers.rays) }, true, 0) &&
			trace(commands, geometry.bvh, *buffers.rays, *buffers.hits, ray_count, true);
		const bool visibility_ready = traced && (!lights.point_shadows || trace_shadows(*buffers.shadow_hits, false)) &&
			(!lights.sun_shadows || trace_shadows(*buffers.sun_shadow_hits, true));
		const auto& view = camera.getViewMatrix();
		const auto signal = try_nrd ? denoiser : Method::kTemporalBilateral;
		const PixelLightingConstants lighting{ { lights, 0u, ray_count }, pixel_count, first_sample != 0 ? 1u : 0u,
			static_cast<uint32_t>(signal), view.m23, { view.m20, view.m21, view.m22 } };
		if (!visibility_ready || !record_shading(shade_, "Shade hits", *buffers.radiance, pixel_count, lighting, true))
		{
			device_.submitCommandList(commands);
			invalidateHistory();
			return false;
		}
	}
	frame.sample_count = rays_per_pixel;
	const uint32_t next = 1 - history_index_;
	const ITexture* filtered = try_nrd
		? selected.nrd->execute(commands, camera, receivers, *buffers.radiance, *buffers.surface[next], rays_per_pixel,
			use_history && previous_denoiser_ == denoiser)
		: nullptr;
	if (nrd_requested && !filtered && !selected.fallback_reported)
	{
		LOG_WARNING("Software GI", "NRD {} is unavailable, using temporal accumulation and bilateral filtering",
			denoiser == Method::kReblur ? "REBLUR" : "RELAX");
		selected.fallback_reported = true;
	}
	if (!filtered && !record_frame(history_, "Temporal accumulation", { DescriptorResource::textureSRV(&receivers.depth),
			DescriptorResource::textureSRV(&receivers.normal), DescriptorResource::bufferSRV(buffers.radiance),
			DescriptorResource::textureSRV(buffers.light[history_index_]), DescriptorResource::textureSRV(buffers.surface[history_index_]),
			DescriptorResource::textureUAV(*buffers.light[next]), DescriptorResource::textureUAV(*buffers.surface[next]) }, false, next))
	{
		device_.submitCommandList(commands);
		invalidateHistory();
		return false;
	}

	{
		PROFILE_GPU(commands, "Bilateral resolve");
		commands.transitionTexture(receivers.depth, State::kDepthWrite, State::kShaderResource);
		commands.transitionTexture(result, State::kShaderResource, State::kRenderTarget);
		commands.setPipelineState(resolve_);
		commands.setRenderTarget(result);
		commands.setFullscreenViewport(result);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::textureSRV(&receivers.normal),
			DescriptorResource::textureSRV(&receivers.base_color), DescriptorResource::textureSRV(&receivers.material),
			DescriptorResource::textureSRV(&receivers.emissive), DescriptorResource::textureSRV(&receivers.specular),
			DescriptorResource::textureSRV(filtered ? filtered : buffers.light[next]), DescriptorResource::textureSRV(buffers.surface[next]) });
		const ResolveConstants constants{ camera.getNearPlane(), camera.getFarPlane(), filtered && denoiser == Method::kReblur ? 1u : 0u };
		commands.setGraphicsRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.draw(3, 0);
		commands.transitionTexture(result, State::kRenderTarget, State::kShaderResource);
		commands.transitionTexture(receivers.depth, State::kShaderResource, State::kDepthWrite);
	}
	if (composite_target && !commands.hasDescriptorBindingFailure())
	{
		PROFILE_GPU(commands, "Composite");
		commands.transitionTexture(*composite_target, State::kShaderResource, State::kRenderTarget);
		commands.setPipelineState(composite_);
		commands.setRenderTarget(*composite_target);
		commands.setFullscreenViewport(*composite_target);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&result) });
		commands.draw(3, 0);
		commands.transitionTexture(*composite_target, State::kRenderTarget, State::kShaderResource);
	}
	const bool succeeded = !commands.hasDescriptorBindingFailure();
	device_.submitCommandList(commands);
	if (!succeeded)
	{
		invalidateHistory();
		return false;
	}

	history_index_ = next;
	history_valid_ = true;
	previous_denoiser_ = filtered ? denoiser : Method::kTemporalBilateral;
	previous_view_projection_ = camera.getViewProjectionMatrix();
	previous_lights_ = lights;
	previous_rays_per_pixel_ = rays_per_pixel;
	geometry_version_ = geometry.version;
	sample_offset_ += rays_per_pixel;
	return true;
}


void SoftwareGiPixelTrace::invalidateHistory()
{
	history_valid_ = false;
	sample_offset_ = 0;
}


SoftwareGiPixelTrace::~SoftwareGiPixelTrace() = default;


SoftwareGiPixelTrace::SoftwareGiPixelTrace(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& generate,
	IPipelineState& shadow, IPipelineState& shade, IPipelineState& history, IPipelineState& resolve, IPipelineState& composite)
	: device_(device)
	, tracer_(tracer)
	, generate_(generate)
	, shadow_(shadow)
	, shade_(shade)
	, history_(history)
	, resolve_(resolve)
	, composite_(composite)
{
}


bool SoftwareGiPixelTrace::resize(uint32_t width, uint32_t height, uint32_t ray_capacity, uint64_t previous_fence)
{
	if (buffers_ && buffers_->width == width && buffers_->height == height && buffers_->ray_capacity == ray_capacity)
	{
		return true;
	}
	if (width == 0 || height == 0)
	{
		return false;
	}
	auto next = std::make_unique<Buffers>(device_.getResourceManager());
	next->width = width;
	next->height = height;
	next->ray_capacity = ray_capacity;
	const size_t scratch_size = tracer_.getTraceScratchSize(ray_capacity);
	if (scratch_size == 0)
	{
		return false;
	}

	next->rays = next->allocateRayBuffer(32, "PixelGiRays");
	next->hits = next->allocateRayBuffer(16, "PixelGiHits");
	next->shadow_rays = next->allocateRayBuffer(32, "PixelGiShadowRays");
	next->shadow_hits = next->allocateRayBuffer(4, "PixelGiShadowHits");
	next->sun_shadow_hits = next->allocateRayBuffer(4, "PixelGiSunShadowHits");
	next->scratch = next->allocateBuffer(scratch_size, 4, "PixelGiTraceScratch", true);
	next->radiance = next->allocateBuffer(size_t{width} * height * 16, 16, "PixelGiRadiance");
	next->light[0] = next->allocateTexture("PixelGiHistoryLight0");
	next->light[1] = next->allocateTexture("PixelGiHistoryLight1");
	next->surface[0] = next->allocateTexture("PixelGiHistorySurface0");
	next->surface[1] = next->allocateTexture("PixelGiHistorySurface1");
	if (!next->rays || !next->hits || !next->shadow_rays || !next->shadow_hits || !next->sun_shadow_hits || !next->scratch || !next->radiance ||
		!next->light[0] || !next->light[1] || !next->surface[0] || !next->surface[1])
	{
		return false;
	}
	if (buffers_ && previous_fence != 0)
	{
		device_.waitForDirectQueue(previous_fence);
	}
	buffers_ = std::move(next);
	invalidateHistory();
	return true;
}


bool SoftwareGiPixelTrace::trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count, bool closest)
{
	auto& buffers = *buffers_;
	PROFILE_GPU(commands, closest ? "Trace closest hits" : "Trace shadow hits");
	transition(commands, { &geometry, &rays, &hits, buffers.scratch }, State::kCommon, State::kUnorderedAccess);
	const bool success = tracer_.trace(commands, geometry, rays, hits, *buffers.scratch, ray_count, closest);
	transition(commands, { &geometry, &rays, &hits, buffers.scratch }, State::kUnorderedAccess, State::kCommon);
	return success;
}

}  // namespace render
