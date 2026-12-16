#include "softwaregipixeltrace.hpp"

#include "deferredrenderformats.hpp"
#include "nrddenoiser.hpp"
#include "radeonraysscene.hpp"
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
	math::Vector3 camera_position;
	uint32_t specular_anti_aliasing;
};

static_assert(sizeof(FrameConstants) == 58 * sizeof(uint32_t));

struct PixelLightingConstants
{
	SoftwareGiLightingConstants lighting;
	uint32_t pixel_count;
	uint32_t accumulate;
	uint32_t denoiser;
	float view_depth_offset;
	float view_depth_direction[3];
	float sky_intensity;
};

static_assert(sizeof(PixelLightingConstants) == 28 * sizeof(uint32_t));

struct BounceLightingConstants
{
	SoftwareGiLightingConstants lighting;
	float sky_intensity;
};

static_assert(sizeof(BounceLightingConstants) == 21 * sizeof(uint32_t));

struct BounceRayConstants
{
	uint32_t pixel_count;
	uint32_t ray_count;
	uint32_t sample_offset;
	uint32_t bounce_index;
};

struct SkyRayConstants
{
	uint32_t pixel_count;
	uint32_t ray_count;
	uint32_t primary_sample_offset;
	uint32_t sky_sample;
	uint32_t sky_sample_count;
	float trace_distance;
	uint32_t bounce_index;
};

constexpr uint32_t kSkySamplesPerHit = 4;

struct ResolveConstants
{
	float near_plane;
	float far_plane;
	uint32_t reblur;
};

// A full-resolution sample fits in one batch. Higher sample counts reuse these ray buffers.
constexpr uint32_t kMaxBatchRays = kSoftwareGiMaxTraceWidth * kSoftwareGiMaxTraceHeight;

using State = EResourceState;

enum class LightingPass
{
	kNone,
	kPrimary,
	kPrimaryWithBounces,
	kBounce,
};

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
		for (IBuffer* buffer : { rays, hits, shadow_rays, shadow_hits, sun_shadow_hits, scratch, radiance,
			bounce_rays[0], bounce_rays[1], bounce_hits[0], bounce_hits[1], bounce_paths, sky_irradiance, specular_weights })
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
	IBuffer* sky_irradiance = nullptr;
	IBuffer* specular_weights = nullptr;
	IBuffer* bounce_rays[2]{};
	IBuffer* bounce_hits[2]{};
	IBuffer* bounce_paths = nullptr;
	ITexture* light[2]{};
	ITexture* surface[2]{};
};


std::unique_ptr<SoftwareGiPixelTrace> SoftwareGiPixelTrace::create(IRenderDevice& device, D3D12RadeonRays& tracer,
	IPipelineState& composite, bool specular)
{
	auto& pipeline_states = device.getPipelineStateManager();
	const auto compute = [&](const char* name, const wchar_t* define, uint32_t srv_count, uint32_t uav_count, uint32_t constants,
		LightingPass lighting = LightingPass::kNone, bool specular_variant = false)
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
		if (specular_variant)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_SPECULAR", L"1");
		}
		if (lighting != LightingPass::kNone)
		{
			desc.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
			desc.resource_layout_state[3] = RootParameter::makeDescriptorTable({
				DescriptorRange{ DescriptorType::kSRV, 0, specular_variant ? 3u : 1u, 2 } });
		}
		if (lighting == LightingPass::kPrimaryWithBounces)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_ACCUMULATED_BOUNCES", L"1");
			desc.resource_layout_state[4] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1, 1 } });
		}
		return pipeline_states.createPipelineState(desc);
	};
	constexpr uint32_t kFrameConstants = sizeof(FrameConstants) / sizeof(uint32_t);
	constexpr uint32_t kLightConstants = sizeof(SoftwareGiLightingConstants) / sizeof(uint32_t);
	constexpr uint32_t kPixelLightConstants = sizeof(PixelLightingConstants) / sizeof(uint32_t);
	auto* generate = compute("gi/software_gi_pixel_history", L"SOFTWARE_GI_GENERATE_RAYS",
		specular ? 7u : 2u, specular ? 2u : 1u, kFrameConstants, LightingPass::kNone, specular);
	auto* shadow = compute("gi/software_gi_update", L"SOFTWARE_GI_SHADOW_RAYS", 3, 1, kLightConstants);
	auto* shade = compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants, LightingPass::kPrimary, specular);
	auto* generate_bounce =
		compute("gi/software_gi_update", L"SOFTWARE_GI_BOUNCE_RAYS", 3, 1, sizeof(BounceRayConstants) / sizeof(uint32_t));
	auto* shade_bounce = compute("gi/software_gi_update", L"SOFTWARE_GI_BOUNCE_RADIANCE", 8, 1,
		sizeof(BounceLightingConstants) / sizeof(uint32_t), LightingPass::kBounce);
	auto* shade_with_bounces = compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
		LightingPass::kPrimaryWithBounces);
	constexpr uint32_t kSkyConstants = sizeof(SkyRayConstants) / sizeof(uint32_t);
	auto* generate_sky = compute("gi/software_gi_sky", L"SOFTWARE_GI_GENERATE_SKY_RAYS", 3, 1, kSkyConstants);
	auto* reduce_sky = compute("gi/software_gi_sky", nullptr, 3, 1, kSkyConstants);
	auto* history = compute("gi/software_gi_pixel_history", nullptr, 5, 2, kFrameConstants);

	GraphicsPipelineDesc desc{};
	desc.shader_state.shader_name = "gi/software_gi_pixel_resolve";
	if (specular)
	{
		desc.shader_state.addDefine(L"SOFTWARE_GI_SPECULAR", L"1");
	}
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, specular ? 9u : 8u } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ResolveConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	auto* resolve = pipeline_states.createPipelineState(desc);
	if (!generate || !shadow || !shade || !generate_bounce || !shade_bounce || !shade_with_bounces || !generate_sky || !reduce_sky || !history || !resolve)
	{
		return nullptr;
	}
	return std::unique_ptr<SoftwareGiPixelTrace>(
		new SoftwareGiPixelTrace(device, tracer, *generate, *shadow, *shade, *generate_bounce, *shade_bounce, *shade_with_bounces,
			*generate_sky, *reduce_sky, *history, *resolve, composite, specular));
}


bool SoftwareGiPixelTrace::execute(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture& result,
	const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
	const RenderPassSettings& settings, const SharedPrimaryRays& primary, ITexture* composite_target, uint64_t previous_fence)
{
	const auto [trace_width, trace_height] = getSoftwareGiPixelTraceSize(result.getWidth(), result.getHeight(),
		specular_ ? ESoftwareGiPixelResolution::k1080p : settings.software_gi_pixel_resolution);
	const uint32_t pixel_count = trace_width * trace_height;
	if (pixel_count == 0 || (specular_ && (!receivers.geometric_normal || !sky.environment || primary)))
	{
		return false;
	}
	const uint32_t rays_per_pixel = specular_ ? 1 :
		std::clamp(settings.software_gi_rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel);
	const uint32_t rays_per_batch = std::min(rays_per_pixel, kMaxBatchRays / pixel_count);
	const bool trace_sky = sky.active();
	const float sky_intensity = trace_sky ? sky.intensity : 0.0f;
	const uint32_t bounce_count = !specular_ && (trace_sky || lights.sun_direction.lengthSq() > 0.0f)
		? std::clamp(settings.software_gi_diffuse_bounces, kSoftwareGiMinDiffuseBounces, kSoftwareGiMaxDiffuseBounces) : 1u;
	const bool trace_bounces = bounce_count > 1;
	if (!resize(trace_width, trace_height, pixel_count * rays_per_batch, trace_bounces, trace_sky, previous_fence))
	{
		return false;
	}
	if (previous_rays_per_pixel_ != rays_per_pixel || previous_shared_primary_ != bool(primary) || previous_bounce_count_ != bounce_count)
	{
		invalidateHistory();
	}
	auto& buffers = *buffers_;
	const bool use_history = history_valid_ && previous_lights_ == lights && previous_sky_ == sky && geometry_version_ == geometry.version;
	// The bilateral fallback has only receiver motion and cannot reproject mirror reflections.
	const bool use_bilateral_history = use_history && (!specular_ || previous_view_ == camera.getViewMatrix());
	using Method = ESoftwareGiDenoiser;
	const auto denoiser = specular_ ? Method::kReblur : settings.software_gi_pixel_denoiser;
	const bool nrd_requested = denoiser == Method::kReblur || denoiser == Method::kRelax;
	auto& selected = nrd_[denoiser == Method::kRelax ? 1 : 0];
	if (nrd_requested && !selected.creation_attempted)
	{
		selected.creation_attempted = true;
		selected.nrd = specular_ ? NrdDenoiser::createForSoftwareSpecular(device_) : NrdDenoiser::createForPixelGi(device_, denoiser);
	}
	const bool try_nrd = nrd_requested && (!specular_ || receivers.specular_response) && selected.nrd &&
		selected.nrd->resize(trace_width, trace_height, previous_fence);
	FrameConstants frame{
		camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), previous_view_projection_,
		buffers.width, buffers.height, sample_offset_, use_bilateral_history && previous_denoiser_ == Method::kTemporalBilateral ? 1u : 0u,
		geometry.distance, rays_per_pixel, camera.getPosition(), settings.specular_anti_aliasing ? 1u : 0u
	};
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, specular_ ? "Software specular" : "GI");

	const auto record_frame = [&](IPipelineState& pipeline, [[maybe_unused]] const char* label, std::initializer_list<DescriptorResource> descriptors,
		bool generate, uint32_t next)
	{
		PROFILE_GPU(commands, label);
		commands.transitionTexture(receivers.depth, State::kDepthWrite, State::kShaderResource);
		if (generate)
		{
			transition(commands, { buffers.rays }, State::kCommon, State::kUnorderedAccess);
			if (specular_)
			{
				transition(commands, { buffers.specular_weights }, State::kCommon, State::kUnorderedAccess);
			}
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
			if (specular_)
			{
				transition(commands, { buffers.specular_weights }, State::kUnorderedAccess, State::kCommon);
			}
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
		const auto& constants, IBuffer& rays, IBuffer& hits, LightingPass lighting = LightingPass::kNone)
	{
		PROFILE_GPU(commands, label);
		const auto inputs = { &rays, &hits, &geometry.vertices };
		const auto surface_inputs = { &geometry.triangles, buffers.shadow_hits, buffers.sun_shadow_hits,
			&geometry.materials, &geometry.surface_vertices };
		const bool shade_hits = lighting != LightingPass::kNone;
		transition(commands, inputs, State::kCommon, State::kShaderResource);
		transition(commands, { &output }, State::kCommon, State::kUnorderedAccess);
		commands.setPipelineState(pipeline);
		if (shade_hits)
		{
			transition(commands, surface_inputs, State::kCommon, State::kShaderResource);
			commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&rays), DescriptorResource::bufferSRV(&hits),
				DescriptorResource::bufferSRV(&geometry.vertices), DescriptorResource::bufferSRV(&geometry.triangles),
				DescriptorResource::bufferSRV(buffers.shadow_hits), DescriptorResource::bufferSRV(buffers.sun_shadow_hits),
				DescriptorResource::bufferSRV(&geometry.materials), DescriptorResource::bufferSRV(&geometry.surface_vertices),
				DescriptorResource::bufferUAV(&output) });
			commands.setDescriptorSet(2, geometry.textures);
			if (trace_sky)
			{
				transition(commands, { buffers.sky_irradiance }, State::kCommon, State::kShaderResource);
			}
			// Keep the root table valid when sky evaluation is disabled in the shader.
			const auto sky_irradiance = DescriptorResource::bufferSRV(trace_sky ? buffers.sky_irradiance : &hits);
			if (specular_)
			{
				transition(commands, { buffers.specular_weights }, State::kCommon, State::kShaderResource);
				commands.setDescriptorSet(3, { sky_irradiance, DescriptorResource::textureSRV(sky.environment),
					DescriptorResource::bufferSRV(buffers.specular_weights) });
			}
			else
			{
				commands.setDescriptorSet(3, { sky_irradiance });
			}
			if (lighting == LightingPass::kPrimaryWithBounces)
			{
				transition(commands, { buffers.bounce_paths }, State::kCommon, State::kShaderResource);
				commands.setDescriptorSet(4, { DescriptorResource::bufferSRV(buffers.bounce_paths) });
			}
		}
		else
		{
			commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&rays), DescriptorResource::bufferSRV(&hits),
				DescriptorResource::bufferSRV(&geometry.vertices), DescriptorResource::bufferUAV(&output) });
		}
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.dispatch((thread_count + 63) / 64, 1, 1);
		if (shade_hits)
		{
			if (lighting == LightingPass::kPrimaryWithBounces)
			{
				transition(commands, { buffers.bounce_paths }, State::kShaderResource, State::kCommon);
			}
			if (trace_sky)
			{
				transition(commands, { buffers.sky_irradiance }, State::kShaderResource, State::kCommon);
			}
			if (specular_)
			{
				transition(commands, { buffers.specular_weights }, State::kShaderResource, State::kCommon);
			}
			transition(commands, surface_inputs, State::kShaderResource, State::kCommon);
		}
		transition(commands, inputs, State::kShaderResource, State::kCommon);
		transition(commands, { &output }, State::kUnorderedAccess, State::kCommon);
		return !commands.hasDescriptorBindingFailure();
	};

	const auto trace_sky_at_hit = [&](uint32_t ray_count, IBuffer& rays, IBuffer& hits, uint32_t bounce_index)
	{
		PROFILE_GPU(commands, "Sky bounce");
		const auto stage = specular_ ? ERayTraceStage::kSpecularSky : ERayTraceStage::kGiSky;
		for (uint32_t sample = 0; sample < kSkySamplesPerHit; ++sample)
		{
			const SkyRayConstants constants{
				pixel_count, ray_count, frame.sample_offset, sample, kSkySamplesPerHit, geometry.distance, bounce_index
			};
			// Sky integration finishes before the direct sun trace reuses these buffers.
			if (!record_shading(generate_sky_, "Generate sky rays", *buffers.shadow_rays, ray_count, constants, rays, hits) ||
				!trace(commands, geometry.bvh, *buffers.shadow_rays, *buffers.sun_shadow_hits, ray_count, false, stage))
			{
				return false;
			}

			transition(commands, { buffers.shadow_rays, buffers.sun_shadow_hits }, State::kCommon, State::kShaderResource);
			transition(commands, { buffers.sky_irradiance }, State::kCommon, State::kUnorderedAccess);
			commands.setPipelineState(reduce_sky_);
			commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(buffers.shadow_rays),
				DescriptorResource::bufferSRV(buffers.sun_shadow_hits), DescriptorResource::textureSRV(sky.environment),
				DescriptorResource::bufferUAV(buffers.sky_irradiance) });
			commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
			commands.dispatch((ray_count + 63) / 64, 1, 1);
			transition(commands, { buffers.sky_irradiance }, State::kUnorderedAccess, State::kCommon);
			transition(commands, { buffers.shadow_rays, buffers.sun_shadow_hits }, State::kShaderResource, State::kCommon);
			if (commands.hasDescriptorBindingFailure())
			{
				return false;
			}
		}
		return true;
	};

	for (uint32_t first_sample = 0; first_sample < rays_per_pixel; first_sample += frame.sample_count)
	{
		const bool shared_batch = first_sample == 0 && primary;
		IBuffer& rays = shared_batch ? *primary.rays : *buffers.rays;
		IBuffer& hits = shared_batch ? *primary.hits : *buffers.hits;
		frame.sample_count = shared_batch ? 1 : std::min(rays_per_batch, rays_per_pixel - first_sample);
		frame.sample_offset = sample_offset_ + first_sample;
		const uint32_t ray_count = pixel_count * frame.sample_count;
		const auto trace_shadows = [&](IBuffer& rays, IBuffer& hits, IBuffer& shadow_hits, bool trace_sun)
		{
			const SoftwareGiLightingConstants constants{ lights, 0u, ray_count, trace_sun ? 1u : 0u };
			const auto sun_stage = specular_ ? ERayTraceStage::kSpecularSun : ERayTraceStage::kGiSun;
			const auto point_stage = specular_ ? ERayTraceStage::kSpecularPoint : ERayTraceStage::kGiPoint;
			return record_shading(shadow_, "Generate shadow rays", *buffers.shadow_rays, ray_count, constants, rays, hits) &&
				trace(commands, geometry.bvh, *buffers.shadow_rays, shadow_hits, ray_count, false, trace_sun ? sun_stage : point_stage);
		};
		const auto trace_secondary_bounces = [&]
		{
			PROFILE_GPU(commands, "Additional diffuse bounces");
			IBuffer* incoming_rays = &rays;
			IBuffer* incoming_hits = &hits;
			for (uint32_t bounce = 1; bounce < bounce_count; ++bounce)
			{
				const uint32_t slot = (bounce - 1) % 2;
				IBuffer& next_rays = *buffers.bounce_rays[slot];
				IBuffer& next_hits = *buffers.bounce_hits[slot];
				const BounceRayConstants ray_constants{ pixel_count, ray_count, frame.sample_offset, bounce };
				const BounceLightingConstants light_constants{ { lights, 0u, ray_count, 0u, bounce }, sky_intensity };
				if (!record_shading(generate_bounce_, "Generate bounce rays", next_rays, ray_count, ray_constants, *incoming_rays,
						*incoming_hits) || !trace(commands, geometry.bvh, next_rays, next_hits, ray_count, true, ERayTraceStage::kGiBounce) ||
					(trace_sky && !trace_sky_at_hit(ray_count, next_rays, next_hits, bounce)) ||
					(lights.sun_shadows && !trace_shadows(next_rays, next_hits, *buffers.sun_shadow_hits, true)) ||
					!record_shading(shade_bounce_, "Shade bounce hits", *buffers.bounce_paths, ray_count, light_constants, next_rays,
						next_hits, LightingPass::kBounce))
				{
					return false;
				}
				incoming_rays = &next_rays;
				incoming_hits = &next_hits;
			}
			return true;
		};
		const auto generate_rays = [&]
		{
			if (specular_)
			{
				return record_frame(generate_, "Generate rays", { DescriptorResource::textureSRV(&receivers.depth),
					DescriptorResource::textureSRV(&receivers.normal), DescriptorResource::textureSRV(receivers.geometric_normal),
					DescriptorResource::textureSRV(&receivers.base_color), DescriptorResource::textureSRV(&receivers.material),
					DescriptorResource::textureSRV(&receivers.emissive), DescriptorResource::textureSRV(&receivers.specular),
					DescriptorResource::bufferUAV(buffers.rays), DescriptorResource::bufferUAV(buffers.specular_weights) }, true, 0);
			}
			return record_frame(generate_, "Generate rays", { DescriptorResource::textureSRV(&receivers.depth),
				DescriptorResource::textureSRV(&receivers.normal), DescriptorResource::bufferUAV(buffers.rays) }, true, 0);
		};
		const auto primary_stage = specular_ ? ERayTraceStage::kSpecularPrimary : ERayTraceStage::kGiPrimary;
		const bool traced = shared_batch || (generate_rays() && trace(commands, geometry.bvh, rays, hits, ray_count, true, primary_stage));
		// Finish the secondary paths before reusing the sun visibility buffer for the first hit.
		const bool visibility_ready = traced && (!trace_bounces || trace_secondary_bounces()) &&
			(!trace_sky || trace_sky_at_hit(ray_count, rays, hits, 0)) &&
			(!lights.point_shadows || trace_shadows(rays, hits, *buffers.shadow_hits, false)) &&
			(!lights.sun_shadows || trace_shadows(rays, hits, *buffers.sun_shadow_hits, true));
		const auto& view = camera.getViewMatrix();
		const auto signal = try_nrd ? denoiser : Method::kTemporalBilateral;
		const PixelLightingConstants lighting{ { lights, 0u, ray_count }, pixel_count, first_sample != 0 ? 1u : 0u,
			static_cast<uint32_t>(signal), view.m23, { view.m20, view.m21, view.m22 }, sky_intensity };
		IPipelineState& shade = trace_bounces ? shade_with_bounces_ : shade_;
		const LightingPass pass = trace_bounces ? LightingPass::kPrimaryWithBounces : LightingPass::kPrimary;
		if (!visibility_ready || !record_shading(shade, "Shade hits", *buffers.radiance, pixel_count, lighting, rays, hits, pass))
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
			use_history && previous_denoiser_ == denoiser, settings.specular_anti_aliasing)
		: nullptr;
	if (nrd_requested && !filtered && !selected.fallback_reported)
	{
		LOG_WARNING(specular_ ? "Software Specular" : "Software GI", "NRD {} is unavailable, using temporal accumulation and bilateral filtering",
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
		const std::array bindings{ DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::textureSRV(&receivers.normal),
			DescriptorResource::textureSRV(&receivers.base_color), DescriptorResource::textureSRV(&receivers.material),
			DescriptorResource::textureSRV(&receivers.emissive), DescriptorResource::textureSRV(&receivers.specular),
			DescriptorResource::textureSRV(filtered ? filtered : buffers.light[next]), DescriptorResource::textureSRV(buffers.surface[next]),
			DescriptorResource::textureSRV(receivers.specular_response ? receivers.specular_response : &receivers.specular) };
		commands.setDescriptorSet(0, std::span(bindings).first(specular_ ? 9 : 8));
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
	previous_view_ = camera.getViewMatrix();
	previous_view_projection_ = camera.getViewProjectionMatrix();
	previous_lights_ = lights;
	previous_sky_ = sky;
	previous_rays_per_pixel_ = rays_per_pixel;
	previous_bounce_count_ = bounce_count;
	previous_shared_primary_ = bool(primary);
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
	IPipelineState& shadow, IPipelineState& shade, IPipelineState& generate_bounce, IPipelineState& shade_bounce, IPipelineState& shade_with_bounces,
	IPipelineState& generate_sky, IPipelineState& reduce_sky, IPipelineState& history, IPipelineState& resolve, IPipelineState& composite,
	bool specular)
	: device_(device)
	, tracer_(tracer)
	, generate_(generate)
	, shadow_(shadow)
	, shade_(shade)
	, generate_bounce_(generate_bounce)
	, shade_bounce_(shade_bounce)
	, shade_with_bounces_(shade_with_bounces)
	, generate_sky_(generate_sky)
	, reduce_sky_(reduce_sky)
	, history_(history)
	, resolve_(resolve)
	, composite_(composite)
	, specular_(specular)
{
}


bool SoftwareGiPixelTrace::resize(uint32_t width, uint32_t height, uint32_t ray_capacity, bool trace_bounces, bool trace_sky,
	uint64_t previous_fence)
{
	if (buffers_ && buffers_->width == width && buffers_->height == height && buffers_->ray_capacity == ray_capacity &&
		(buffers_->bounce_paths != nullptr) == trace_bounces && (buffers_->sky_irradiance != nullptr) == trace_sky)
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
	if (specular_)
	{
		next->specular_weights = next->allocateRayBuffer(16, "SoftwareSpecularWeights");
		if (!next->specular_weights)
		{
			return false;
		}
	}
	if (trace_bounces)
	{
		next->bounce_rays[0] = next->allocateRayBuffer(32, "PixelGiBounceRays0");
		next->bounce_rays[1] = next->allocateRayBuffer(32, "PixelGiBounceRays1");
		next->bounce_hits[0] = next->allocateRayBuffer(16, "PixelGiBounceHits0");
		next->bounce_hits[1] = next->allocateRayBuffer(16, "PixelGiBounceHits1");
		next->bounce_paths = next->allocateRayBuffer(6 * sizeof(float), "PixelGiBouncePaths");
		if (!next->bounce_rays[0] || !next->bounce_rays[1] || !next->bounce_hits[0] || !next->bounce_hits[1] || !next->bounce_paths)
		{
			return false;
		}
	}
	if (trace_sky)
	{
		next->sky_irradiance = next->allocateRayBuffer(16, "PixelGiSkyIrradiance");
		if (!next->sky_irradiance)
		{
			return false;
		}
	}
	if (buffers_ && previous_fence != 0)
	{
		device_.waitForDirectQueue(previous_fence);
	}
	buffers_ = std::move(next);
	invalidateHistory();
	return true;
}


bool SoftwareGiPixelTrace::trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count, bool closest,
	ERayTraceStage stage)
{
	auto& buffers = *buffers_;
	PROFILE_GPU(commands, closest ? "Trace closest hits" : "Trace shadow hits");
	transition(commands, { &geometry, &rays, &hits, buffers.scratch }, State::kCommon, State::kUnorderedAccess);
	const bool success = tracer_.trace(commands, geometry, rays, hits, *buffers.scratch, ray_count, closest, stage);
	transition(commands, { &geometry, &rays, &hits, buffers.scratch }, State::kUnorderedAccess, State::kCommon);
	return success;
}

}  // namespace render
