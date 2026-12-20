#include "softwaregipixeltrace.hpp"

#include "adaptiveraysampling.hpp"
#include "diffusescreentrace.hpp"
#include "hitlightingcache.hpp"
#include "deferredrenderformats.hpp"
#include "nrddenoiser.hpp"
#include "radeonraysscene.hpp"
#include "passes/shadows/directionalshadowpass.hpp"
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
#include <cmath>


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
	uint32_t history_sample_limit;
	float distance;
	uint32_t sample_count;
	math::Vector3 camera_position;
	uint32_t specular_anti_aliasing;
	uint32_t use_ssr_fallback;
};

static_assert(sizeof(FrameConstants) == 59 * sizeof(uint32_t));

struct PixelLightingConstants
{
	SoftwareGiLightingConstants lighting;
	uint32_t pixel_count;
	uint32_t accumulate;
	uint32_t denoiser;
	float view_depth_offset;
	float view_depth_direction[3];
	float sky_intensity;
	uint32_t trace_width;
	uint32_t trace_height;
	uint32_t use_ssr_fallback;
	uint32_t use_screen_hits;
	uint32_t hit_cache_mask;
};

static_assert(sizeof(PixelLightingConstants) == 33 * sizeof(uint32_t));

struct BounceLightingConstants
{
	SoftwareGiLightingConstants lighting;
	float sky_intensity;
	uint32_t merge_sky;
	uint32_t terminal_bounce;
	uint32_t terminal_any_hit;
};

static_assert(sizeof(BounceLightingConstants) == 24 * sizeof(uint32_t));

struct BounceRayConstants
{
	uint32_t pixel_count;
	uint32_t ray_count;
	uint32_t sample_offset;
	uint32_t bounce_index;
};

struct SunShadowConstants
{
	math::Vector3 sun_direction;
	uint32_t ray_count;
	float sun_trace_distance;
	uint32_t depth_coverage_mask;
	uint32_t padding[2];
	DirectionalShadowSamplingConstants sampling;
};

static_assert(sizeof(SunShadowConstants) == 55 * sizeof(uint32_t));

bool sameSunLighting(const SoftwareGiLights& previous, const SoftwareGiLights& current)
{
	return previous.sun_direction == current.sun_direction && previous.sun_gain == current.sun_gain &&
		previous.sun_shadows == current.sun_shadows && previous.sun_trace_distance == current.sun_trace_distance;
}


uint32_t getSunDepthCoverage(const DirectionalShadowSamplingConstants& shadow, const math::AABB& bounds)
{
	if (!bounds.isValid() || shadow.split_depths_and_blend.z <= 0.0f)
	{
		return 0;
	}
	const math::Vector3 center = bounds.center();
	const math::Vector3 extent = bounds.extent();
	uint32_t coverage = 0;
	for (uint32_t cascade = 0; cascade < kDirectionalShadowCascadeCount; ++cascade)
	{
		const math::Vector4& row = shadow.light_projection_rows[cascade][2];
		const math::Vector3 axis(row.x, row.y, row.z);
		const math::Vector3 absolute_axis(std::abs(row.x), std::abs(row.y), std::abs(row.z));
		// Reject cascades whose light-side near plane can clip any possible BVH blocker.
		if (axis.dot(center) + row.w - absolute_axis.dot(extent) >= 0.0f)
		{
			coverage |= 1u << cascade;
		}
	}
	return coverage;
}

struct SkyRayConstants
{
	uint32_t pixel_count;
	uint32_t first_hit;
	uint32_t hit_count;
	uint32_t primary_sample_offset;
	uint32_t sky_sample_count;
	float trace_distance;
	uint32_t bounce_index;
	uint32_t cache_batch;
	uint32_t cache_mask;
	uint32_t terminal_sky;
	uint32_t specular;
	float sky_intensity;
};

static_assert(sizeof(SkyRayConstants) == 12 * sizeof(uint32_t));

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
	kGenerateBounce,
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

	IBuffer* allocateBuffer(size_t size, uint32_t stride, const char* name)
	{
		const auto usage = EBufferUsage::kUnorderedAccess | EBufferUsage::kStructured;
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
		for (IBuffer* buffer : { rays, hits, shadow_rays, shadow_hits, sun_shadow_hits, sun_csm_results, radiance,
			bounce_rays[0], bounce_rays[1], bounce_hits[0], bounce_hits[1], bounce_paths, sky_irradiance, specular_weights, cached_hit_lighting })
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
	IBuffer* sun_csm_results = nullptr;
	IBuffer* cached_hit_lighting = nullptr;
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
		LightingPass lighting = LightingPass::kNone, bool specular_variant = false, bool sky_cache = false, bool hit_cache = false)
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
		if (sky_cache)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_SKY_CACHE", L"1");
		}
		if (lighting != LightingPass::kNone && lighting != LightingPass::kGenerateBounce)
		{
			desc.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
			desc.resource_layout_state[3] = RootParameter::makeDescriptorTable({
				DescriptorRange{ DescriptorType::kSRV, 0, specular_variant ? 6u : (lighting == LightingPass::kBounce ? 2u : 3u), 2 } });
		}
		if (lighting == LightingPass::kPrimaryWithBounces)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_ACCUMULATED_BOUNCES", L"1");
			desc.resource_layout_state[4] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1, 1 } });
		}
		if (hit_cache)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_HIT_LIGHTING_CACHE", L"1");
			const uint32_t slot = lighting == LightingPass::kPrimaryWithBounces ? 5u : 4u;
			desc.resource_layout_state[slot] = RootParameter::makeDescriptorTable({
				DescriptorRange{ specular_variant ? DescriptorType::kSRV : DescriptorType::kUAV, 0, specular_variant ? 1u : 2u, 3 } });
		}
		return pipeline_states.createPipelineState(desc);
	};
	constexpr uint32_t kFrameConstants = sizeof(FrameConstants) / sizeof(uint32_t);
	constexpr uint32_t kLightConstants = sizeof(SoftwareGiLightingConstants) / sizeof(uint32_t);
	constexpr uint32_t kPixelLightConstants = sizeof(PixelLightingConstants) / sizeof(uint32_t);
	auto* generate = compute("gi/software_gi_pixel_history", L"SOFTWARE_GI_GENERATE_RAYS",
		specular ? 8u : 3u, specular ? 2u : 1u, kFrameConstants, LightingPass::kNone, specular);
	auto* shadow = compute("gi/software_gi_update", L"SOFTWARE_GI_SHADOW_RAYS", 3, 1, kLightConstants);
	auto* csm_shadow = compute("gi/software_gi_sun_shadow", nullptr, 5, 2, sizeof(SunShadowConstants) / sizeof(uint32_t));
	auto* csm_merge = compute("gi/software_gi_sun_shadow", L"SOFTWARE_GI_MERGE_SUN_SHADOW", 1, 1, 1);
	auto* shade = compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants, LightingPass::kPrimary, specular);
	auto* generate_bounce =
		compute("gi/software_gi_update", L"SOFTWARE_GI_BOUNCE_RAYS", 6, 1, sizeof(BounceRayConstants) / sizeof(uint32_t),
			LightingPass::kGenerateBounce);
	auto* shade_bounce = compute("gi/software_gi_update", L"SOFTWARE_GI_BOUNCE_RADIANCE", 8, 1,
		sizeof(BounceLightingConstants) / sizeof(uint32_t), LightingPass::kBounce);
	auto* shade_with_bounces = compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
		LightingPass::kPrimaryWithBounces, specular);
	const HitCachePipelines hit_cache{
		compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
			LightingPass::kPrimary, specular, false, true),
		compute("gi/software_gi_update", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
			LightingPass::kPrimaryWithBounces, specular, false, true)
	};
	constexpr uint32_t kSkyConstants = sizeof(SkyRayConstants) / sizeof(uint32_t);
	auto* generate_sky = compute("gi/software_gi_sky", L"SOFTWARE_GI_GENERATE_SKY_RAYS", 6, 1, kSkyConstants);
	auto* reduce_sky = compute("gi/software_gi_sky", nullptr, 3, 1, kSkyConstants);
	const SkyCachePipelines sky_cache{
		compute("gi/software_gi_sky", L"SOFTWARE_GI_CLAIM_SKY_CACHE", 4, 3, kSkyConstants, LightingPass::kNone, false, true),
		compute("gi/software_gi_sky", L"SOFTWARE_GI_GENERATE_SKY_RAYS", 10, 1, kSkyConstants, LightingPass::kNone, false, true),
		compute("gi/software_gi_sky", nullptr, 9, 2, kSkyConstants, LightingPass::kNone, false, true),
		compute("gi/software_gi_sky", L"SOFTWARE_GI_TERMINAL_SKY", 9, 2, kSkyConstants, LightingPass::kNone, false, true)
	};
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
			*generate_sky, *reduce_sky, sky_cache, hit_cache, *history, *resolve, composite, csm_shadow, csm_merge, specular));
}


SoftwareGiPixelTrace::TraceFrame SoftwareGiPixelTrace::prepareFrame(const SoftwareGiReceivers& receivers, const SoftwareGiLights& lights,
	const SoftwareGiSky& sky, const RenderPassSettings& settings, const SharedPrimaryRays& primary, uint64_t previous_fence,
	SkyBounceCache* sky_cache)
{
	const auto resolution = specular_ ? settings.software_specular_resolution : settings.software_gi_pixel_resolution;
	const auto [trace_width, trace_height] = getSoftwareGiPixelTraceSize(receivers.depth.getWidth(), receivers.depth.getHeight(), resolution);
	const uint32_t pixel_count = trace_width * trace_height;
	if (pixel_count == 0 || !receivers.geometric_normal || (specular_ && !sky.environment))
	{
		return {};
	}
	const uint32_t rays_per_pixel = specular_ ? 1 :
		std::clamp(settings.software_gi_rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel);
	const uint32_t rays_per_batch = std::min(rays_per_pixel, kMaxBatchRays / pixel_count);
	const bool trace_sky = sky.active();
	const bool merge_sky_bounces = trace_sky && (specular_ || settings.software_gi_merge_sky_bounces);
	const bool separate_sky = trace_sky && !merge_sky_bounces;
	const bool use_sky_cache = trace_sky && sky_cache && sky_cache_pipelines_;
	const uint32_t bounce_count = !specular_ && (trace_sky || lights.sun_direction.lengthSq() > 0.0f)
		? std::clamp(settings.software_gi_diffuse_bounces, kSoftwareGiMinDiffuseBounces, kSoftwareGiMaxDiffuseBounces) : 1u;
	const uint32_t bounce_segments = bounce_count - 1 + (merge_sky_bounces ? 1u : 0u);
	const uint32_t ray_capacity = std::max(pixel_count * rays_per_batch, separate_sky ? kSkySamplesPerHit : 1u);
	if (!resize(trace_width, trace_height, ray_capacity, bounce_segments, separate_sky, previous_fence))
	{
		return {};
	}
	const float screen_distance = !specular_ && receivers.diffuse_screen_source
		? DiffuseScreenTrace::clampDistance(settings.ssgi_max_trace_distance, receivers.depth_pyramid) : 0.0f;
	const bool screen_hierarchy = screen_distance > 0.0f && receivers.depth_pyramid;
	const bool screen_reprojection = screen_distance > 0.0f && settings.software_gi_reproject_hits;
	if (previous_rays_per_pixel_ != rays_per_pixel || previous_shared_primary_ != primary.from_sky ||
		previous_bounce_count_ != bounce_count || previous_sky_cache_ != use_sky_cache || previous_merge_sky_bounces_ != merge_sky_bounces ||
		previous_sun_csm_ != settings.software_gi_sun_csm || previous_ssr_fallback_ != (specular_ && receivers.ssr_hits != nullptr) ||
		previous_ssr_hierarchical_ != (specular_ && receivers.ssr_hits != nullptr && receivers.ssr_hierarchical) ||
		previous_screen_distance_ != screen_distance || previous_screen_hierarchy_ != screen_hierarchy ||
		previous_screen_reprojection_ != screen_reprojection || previous_adaptive_block_size_ != getAdaptiveRayBlockSize(resolution))
	{
		invalidateHistory();
	}
	return { pixel_count, rays_per_pixel, rays_per_batch, bounce_count, use_sky_cache, merge_sky_bounces };
}


bool SoftwareGiPixelTrace::generatePrimary(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	const RenderPassSettings& settings, SharedPrimaryRays& output, float distance, uint32_t sample_offset, uint32_t sample_count,
	uint64_t previous_fence, bool allow_adaptive)
{
	PROFILE_GPU(commands, "Generate rays");
	auto& buffers = *buffers_;
	output.screen_hits = nullptr;
	if (!specular_ && receivers.diffuse_screen_source && !screen_trace_initialized_)
	{
		screen_trace_ = DiffuseScreenTrace::create(device_);
		screen_trace_initialized_ = true;
	}
	const bool use_screen_trace = !specular_ && receivers.diffuse_screen_source && screen_trace_ &&
		screen_trace_->prepare(buffers.ray_capacity, previous_fence);
	const auto resolution = specular_ ? settings.software_specular_resolution : settings.software_gi_pixel_resolution;
	const uint32_t adaptive_block_size = getAdaptiveRayBlockSize(resolution);
	bool classify_adaptive = false;
	if (allow_adaptive && adaptive_block_size > 1 && !output.adaptive_samples)
	{
		if (!adaptive_)
		{
			adaptive_ = AdaptiveRaySampling::create(device_, specular_);
		}
		if (adaptive_ && adaptive_->prepare(buffers.width, buffers.height, previous_fence))
		{
			output.adaptive_samples = adaptive_.get();
			classify_adaptive = true;
		}
	}
	const FrameConstants frame{
		camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), previous_view_projection_,
		buffers.width, buffers.height, sample_offset, 0, distance, sample_count, camera.getPosition(), settings.specular_anti_aliasing ? 1u : 0u,
		specular_ && receivers.ssr_hits ? 1u : 0u
	};
	commands.transitionTexture(receivers.depth, State::kDepthWrite, State::kShaderResource);
	transition(commands, { output.rays }, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(generate_);
	const auto rays = DescriptorResource::bufferUAV(output.rays, output.first_ray, output.ray_count);
	if (specular_)
	{
		transition(commands, { buffers.specular_weights }, State::kCommon, State::kUnorderedAccess);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth),
			DescriptorResource::textureSRV(&receivers.normal), DescriptorResource::textureSRV(receivers.geometric_normal),
			DescriptorResource::textureSRV(&receivers.base_color), DescriptorResource::textureSRV(&receivers.material),
			DescriptorResource::textureSRV(&receivers.emissive), DescriptorResource::textureSRV(&receivers.specular),
			DescriptorResource::textureSRV(receivers.ssr_hits ? receivers.ssr_hits : &receivers.specular),
			rays, DescriptorResource::bufferUAV(buffers.specular_weights) });
	}
	else
	{
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::textureSRV(&receivers.normal),
			DescriptorResource::textureSRV(receivers.geometric_normal), rays });
	}
	commands.setComputeRoot32BitConstants(1, sizeof(frame) / sizeof(uint32_t), &frame);
	commands.dispatch((buffers.width + 7) / 8, (buffers.height + 7) / 8, 1);
	bool success = !commands.hasDescriptorBindingFailure();
	if (success && output.adaptive_samples)
	{
		const uint32_t frame_sample_count = specular_ ? 1u :
			std::clamp(settings.software_gi_rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel);
		success = (!classify_adaptive || output.adaptive_samples->classify(commands, camera, receivers.depth, receivers.normal,
			*receivers.geometric_normal, sample_offset_ / frame_sample_count, adaptive_block_size, specular_ ? &receivers : nullptr)) &&
			output.adaptive_samples->mask(commands, *output.rays, output.first_ray, output.ray_count);
	}
	if (success && use_screen_trace)
	{
		commands.bufferUavBarrier(*output.rays);
		success = screen_trace_->execute(commands, camera, receivers.depth, *receivers.geometric_normal, receivers.depth_pyramid,
			*output.rays, buffers.width, buffers.height, output.ray_count, settings.ssgi_max_trace_distance);
		output.screen_hits = success ? screen_trace_->getHits() : nullptr;
	}
	if (specular_)
	{
		transition(commands, { buffers.specular_weights }, State::kUnorderedAccess, State::kCommon);
	}
	transition(commands, { output.rays }, State::kUnorderedAccess, State::kCommon);
	commands.transitionTexture(receivers.depth, State::kShaderResource, State::kDepthWrite);
	return success && !commands.hasDescriptorBindingFailure();
}


bool SoftwareGiPixelTrace::preparePrimary(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
	const RenderPassSettings& settings, SharedPrimaryRays& output, uint64_t previous_fence, SkyBounceCache* sky_cache)
{
	const auto frame = prepareFrame(receivers, lights, sky, settings, output, previous_fence, sky_cache);
	return frame.pixel_count != 0 && frame.pixel_count == output.ray_count &&
		generatePrimary(commands, camera, receivers, settings, output, geometry.distance, sample_offset_, 1, previous_fence);
}


bool SoftwareGiPixelTrace::generateBounceRays(ICommandList& commands, const SoftwareGiTraceGeometry& geometry,
	const SharedRayRange& input, const SharedRayRange& output, uint32_t pixel_count, uint32_t sample_offset, uint32_t bounce)
{
	PROFILE_GPU(commands, "Generate paired bounce rays");
	const auto inputs = { input.rays, input.hits, &geometry.vertices, &geometry.triangles, &geometry.materials, &geometry.surface_vertices };
	transition(commands, inputs, State::kCommon, State::kShaderResource);
	transition(commands, { output.rays }, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(generate_bounce_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(input.rays, input.first_ray, input.ray_count),
		DescriptorResource::bufferSRV(input.hits, input.first_ray, input.ray_count), DescriptorResource::bufferSRV(&geometry.vertices),
		DescriptorResource::bufferSRV(&geometry.triangles), DescriptorResource::bufferSRV(&geometry.materials),
		DescriptorResource::bufferSRV(&geometry.surface_vertices), DescriptorResource::bufferUAV(output.rays, output.first_ray, output.ray_count) });
	const BounceRayConstants constants{ pixel_count, input.ray_count, sample_offset, bounce };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.dispatch((input.ray_count + 63) / 64, 1, 1);
	transition(commands, { output.rays }, State::kUnorderedAccess, State::kCommon);
	transition(commands, inputs, State::kShaderResource, State::kCommon);
	return !commands.hasDescriptorBindingFailure();
}


bool SoftwareGiPixelTrace::prepareFirstBounce(ICommandList& commands, const SoftwareGiReceivers& receivers,
	const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky, const RenderPassSettings& settings,
	const SharedPrimaryRays& primary, const SharedRayRange& output, uint64_t previous_fence, SkyBounceCache* sky_cache)
{
	const auto frame = prepareFrame(receivers, lights, sky, settings, primary, previous_fence, sky_cache);
	if (frame.pixel_count == 0 || (frame.bounce_count == 1 && !frame.merge_sky_bounces))
	{
		return false;
	}
	const uint32_t count = frame.pixel_count * std::min(frame.rays_per_batch, primary.ray_count / frame.pixel_count);
	if (count != output.ray_count)
	{
		return false;
	}
	const SharedRayRange input{ primary.rays, primary.hits, primary.first_ray, count };
	return generateBounceRays(commands, geometry, input, output, frame.pixel_count, sample_offset_, 1);
}


bool SoftwareGiPixelTrace::generateShadowRays(ICommandList& commands, const SoftwareGiTraceGeometry& geometry,
	const SoftwareGiLights& lights, const SharedRayRange& input, const SharedRayRange& output, bool sun)
{
	PROFILE_GPU(commands, "Generate paired shadow rays");
	const auto inputs = { input.rays, input.hits, &geometry.vertices };
	transition(commands, inputs, State::kCommon, State::kShaderResource);
	transition(commands, { output.rays }, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(shadow_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(input.rays, input.first_ray, input.ray_count),
		DescriptorResource::bufferSRV(input.hits, input.first_ray, input.ray_count), DescriptorResource::bufferSRV(&geometry.vertices),
		DescriptorResource::bufferUAV(output.rays, output.first_ray, output.ray_count) });
	const SoftwareGiLightingConstants constants{ lights, 0u, input.ray_count, sun ? 1u : 0u };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.dispatch((input.ray_count + 63) / 64, 1, 1);
	transition(commands, { output.rays }, State::kUnorderedAccess, State::kCommon);
	transition(commands, inputs, State::kShaderResource, State::kCommon);
	return !commands.hasDescriptorBindingFailure();
}


bool SoftwareGiPixelTrace::execute(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture& result,
	const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
	const RenderPassSettings& settings, const SharedPrimaryRays& primary, ITexture* composite_target, uint64_t previous_fence,
	SkyBounceCache* sky_cache, HitLightingCache* hit_cache)
{
	used_screen_trace_ = false;
	used_hit_cache_ = false;
	const auto [pixel_count, rays_per_pixel, rays_per_batch, bounce_count, sky_cache_available, merge_sky_bounces] =
		prepareFrame(receivers, lights, sky, settings, primary, previous_fence, sky_cache);
	if (pixel_count == 0)
	{
		return false;
	}
	const bool trace_bounces = bounce_count > 1 || merge_sky_bounces;
	const bool separate_sky = sky.active() && !merge_sky_bounces;
	const float sky_intensity = sky.active() ? sky.intensity : 0.0f;
	auto& buffers = *buffers_;
	const DirectionalShadowPass* csm = lights.sun_shadows && csm_shadow_ && csm_merge_ ? receivers.sun_shadow : nullptr;
	const IBuffer* receiver_coverage = csm ? csm->getReceiverCoverage() : nullptr;
	const uint32_t csm_depth_coverage = receiver_coverage ? getSunDepthCoverage(csm->getSamplingConstants(), geometry.bounds) : 0u;
	if (csm_depth_coverage && !buffers.sun_csm_results)
	{
		buffers.sun_csm_results = buffers.allocateRayBuffer(sizeof(uint32_t), "PixelGiSunCsmResults");
	}
	const bool use_sun_csm = csm_depth_coverage != 0 && buffers.sun_csm_results;
	const bool use_ssr_fallback = specular_ && receivers.ssr_hits != nullptr;
	bool use_history = history_valid_ && previous_sky_ == sky && geometry_version_ == geometry.version &&
		sameSunLighting(previous_lights_, lights);
	// The bilateral fallback has only receiver motion and cannot reproject mirror reflections.
	const bool use_bilateral_history = use_history && previous_denoiser_ == ESoftwareGiDenoiser::kTemporalBilateral &&
		(!specular_ || previous_view_ == camera.getViewMatrix());
	// Unlike NRD, the fallback has no local anti-lag. Shorten its history on point light changes.
	// A point light can disappear from the active set entirely. Keep history outside its influence
	// and let the denoiser adapt to the changed radiance instead of restarting both full-screen signals.
	const bool point_light_changed = use_history && previous_lights_ != lights;
	const uint32_t history_sample_limit = point_light_changed ? 8u : 64u;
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
		selected.nrd->resize(buffers.width, buffers.height, previous_fence);
	FrameConstants frame{
		camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), previous_view_projection_,
		buffers.width, buffers.height, sample_offset_, use_bilateral_history ? history_sample_limit : 0u,
		geometry.distance, rays_per_pixel, camera.getPosition(), settings.specular_anti_aliasing ? 1u : 0u, use_ssr_fallback ? 1u : 0u
	};
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect,
		specular_ ? "Indirect Specular" : "Indirect Diffuse/Surface Lighting");
	const bool cache_pipelines_ready = hit_cache_pipelines_.shade && hit_cache_pipelines_.shade_with_bounces;
	if (hit_cache && cache_pipelines_ready && specular_ && !buffers.cached_hit_lighting)
	{
		buffers.cached_hit_lighting = buffers.allocateRayBuffer(sizeof(float) * 4, "CachedSpecularHitLighting");
	}
	const bool cache_ready = hit_cache && cache_pipelines_ready &&
		(specular_ ? buffers.cached_hit_lighting != nullptr : hit_cache->begin(commands));
	// The full hit lighting cache already supplies sky radiance for its accepted specular hits.
	// For the sparse remainder the extra sky cache passes cost more than the avoided terminal rays.
	const bool use_sky_cache = sky_cache_available && !(specular_ && cache_ready);
	if (previous_hit_cache_ != cache_ready)
	{
		use_history = false;
		frame.history_sample_limit = 0;
	}

	SharedPrimaryRays active_primary;
	bool use_hit_cache = false;
	const auto ray_srv = [&](IBuffer& rays)
	{
		if (&rays == active_primary.bounce.rays)
		{
			return DescriptorResource::bufferSRV(&rays, active_primary.bounce.first_ray, active_primary.bounce.ray_count);
		}
		return &rays == active_primary.rays ? DescriptorResource::bufferSRV(&rays, active_primary.first_ray, active_primary.ray_count)
			: DescriptorResource::bufferSRV(&rays);
	};
	const auto hit_srv = [&](IBuffer& hits)
	{
		if (&hits == active_primary.bounce.hits)
		{
			return DescriptorResource::bufferSRV(&hits, active_primary.bounce.first_ray, active_primary.bounce.ray_count);
		}
		return &hits == active_primary.hits ? DescriptorResource::bufferSRV(&hits, active_primary.first_ray, active_primary.ray_count)
			: DescriptorResource::bufferSRV(&hits);
	};
	const auto record_frame = [&](IPipelineState& pipeline, [[maybe_unused]] const char* label, std::initializer_list<DescriptorResource> descriptors,
		uint32_t next)
	{
		PROFILE_GPU(commands, label);
		commands.transitionTexture(receivers.depth, State::kDepthWrite, State::kShaderResource);
		transition(commands, { buffers.radiance }, State::kCommon, State::kShaderResource);
		commands.transitionTexture(*buffers.light[next], State::kShaderResource, State::kUnorderedAccess);
		commands.transitionTexture(*buffers.surface[next], State::kShaderResource, State::kUnorderedAccess);
		commands.setPipelineState(pipeline);
		commands.setDescriptorSet(0, descriptors);
		commands.setComputeRoot32BitConstants(1, sizeof(frame) / sizeof(uint32_t), &frame);
		commands.dispatch((buffers.width + 7) / 8, (buffers.height + 7) / 8, 1);
		transition(commands, { buffers.radiance }, State::kShaderResource, State::kCommon);
		commands.transitionTexture(*buffers.light[next], State::kUnorderedAccess, State::kShaderResource);
		commands.transitionTexture(*buffers.surface[next], State::kUnorderedAccess, State::kShaderResource);
		commands.transitionTexture(receivers.depth, State::kShaderResource, State::kDepthWrite);
		return !commands.hasDescriptorBindingFailure();
	};

	const auto record_shading = [&](IPipelineState& pipeline, [[maybe_unused]] const char* label, IBuffer& output, uint32_t thread_count,
		const auto& constants, IBuffer& rays, IBuffer& hits, LightingPass lighting = LightingPass::kNone)
	{
		PROFILE_GPU(commands, label);
		const auto inputs = { &rays, &hits, &geometry.vertices };
		const auto normal_inputs = { &geometry.triangles, &geometry.materials, &geometry.surface_vertices };
		const bool primary_lighting = lighting == LightingPass::kPrimary || lighting == LightingPass::kPrimaryWithBounces;
		const bool paired_point = primary_lighting && active_primary.point;
		const bool paired_sun = primary_lighting && active_primary.sun;
		IBuffer* point_buffer = paired_point ? active_primary.point.hits : buffers.shadow_hits;
		IBuffer* sun_buffer = paired_sun ? active_primary.sun.hits : buffers.sun_shadow_hits;
		const auto point_hits = paired_point
			? DescriptorResource::bufferSRV(active_primary.point.hits, active_primary.point.first_ray, active_primary.point.ray_count)
			: DescriptorResource::bufferSRV(buffers.shadow_hits);
		const auto sun_hits = paired_sun
			? DescriptorResource::bufferSRV(active_primary.sun.hits, active_primary.sun.first_ray, active_primary.sun.ray_count)
			: DescriptorResource::bufferSRV(buffers.sun_shadow_hits);
		const auto surface_inputs = { &geometry.triangles, point_buffer, sun_buffer,
			&geometry.materials, &geometry.surface_vertices };
		const bool generate_bounce = lighting == LightingPass::kGenerateBounce;
		const bool shade_hits = lighting != LightingPass::kNone && !generate_bounce;
		const bool shade_specular = specular_ && shade_hits && lighting != LightingPass::kBounce;
		const bool shade_screen_hits = !specular_ && primary_lighting && active_primary.screen_hits && receivers.diffuse_screen_source;
		const bool cache_primary = primary_lighting && use_hit_cache;
		transition(commands, inputs, State::kCommon, State::kShaderResource);
		transition(commands, { &output }, State::kCommon, State::kUnorderedAccess);
		commands.setPipelineState(pipeline);
		if (shade_hits)
		{
			transition(commands, surface_inputs, State::kCommon, State::kShaderResource);
			commands.setDescriptorSet(0, { ray_srv(rays), hit_srv(hits),
				DescriptorResource::bufferSRV(&geometry.vertices), DescriptorResource::bufferSRV(&geometry.triangles),
				point_hits, sun_hits,
				DescriptorResource::bufferSRV(&geometry.materials), DescriptorResource::bufferSRV(&geometry.surface_vertices),
				DescriptorResource::bufferUAV(&output) });
			commands.setDescriptorSet(2, geometry.textures);
			if (separate_sky)
			{
				transition(commands, { buffers.sky_irradiance }, State::kCommon, State::kShaderResource);
			}
			// Keep the root table valid when sky evaluation is disabled in the shader.
			const auto sky_irradiance = DescriptorResource::bufferSRV(separate_sky ? buffers.sky_irradiance : &hits);
			if (shade_specular)
			{
				transition(commands, { buffers.specular_weights }, State::kCommon, State::kShaderResource);
				commands.setDescriptorSet(3, { sky_irradiance, DescriptorResource::textureSRV(sky.environment),
					DescriptorResource::bufferSRV(buffers.specular_weights),
					DescriptorResource::textureSRV(use_ssr_fallback ? receivers.ssr_hits : &receivers.specular),
					DescriptorResource::textureSRV(use_ssr_fallback ? receivers.ssr_source_lighting : &receivers.specular),
					DescriptorResource::textureSRV(receivers.specular_response ? receivers.specular_response : &receivers.specular) });
			}
			else if (lighting == LightingPass::kBounce)
			{
				commands.setDescriptorSet(3, { sky_irradiance,
					DescriptorResource::textureSRV(sky.environment ? sky.environment : &receivers.base_color) });
			}
			else
			{
				if (shade_screen_hits)
				{
					transition(commands, { active_primary.screen_hits }, State::kCommon, State::kShaderResource);
				}
				const auto screen_hits = shade_screen_hits
					? DescriptorResource::bufferSRV(active_primary.screen_hits, active_primary.first_ray, active_primary.ray_count)
					: hit_srv(hits);
				commands.setDescriptorSet(3, { sky_irradiance, screen_hits,
					DescriptorResource::textureSRV(shade_screen_hits ? receivers.diffuse_screen_source : &receivers.base_color) });
			}
			if (lighting == LightingPass::kPrimaryWithBounces)
			{
				transition(commands, { buffers.bounce_paths }, State::kCommon, State::kShaderResource);
				commands.setDescriptorSet(4, { DescriptorResource::bufferSRV(buffers.bounce_paths) });
			}
			if (cache_primary)
			{
				const uint32_t slot = lighting == LightingPass::kPrimaryWithBounces ? 5u : 4u;
				if (specular_)
				{
					transition(commands, { buffers.cached_hit_lighting }, State::kCommon, State::kShaderResource);
					commands.setDescriptorSet(slot, { DescriptorResource::bufferSRV(buffers.cached_hit_lighting) });
				}
				else
				{
					transition(commands, { &hit_cache->owners(), &hit_cache->entries() }, State::kCommon, State::kUnorderedAccess);
					commands.setDescriptorSet(slot, { DescriptorResource::bufferUAV(&hit_cache->owners()),
						DescriptorResource::bufferUAV(&hit_cache->entries()) });
				}
			}
		}
		else if (generate_bounce)
		{
			transition(commands, normal_inputs, State::kCommon, State::kShaderResource);
			commands.setDescriptorSet(0, { ray_srv(rays), hit_srv(hits), DescriptorResource::bufferSRV(&geometry.vertices),
				DescriptorResource::bufferSRV(&geometry.triangles), DescriptorResource::bufferSRV(&geometry.materials),
				DescriptorResource::bufferSRV(&geometry.surface_vertices), DescriptorResource::bufferUAV(&output) });
		}
		else
		{
			commands.setDescriptorSet(0, { ray_srv(rays), hit_srv(hits),
				DescriptorResource::bufferSRV(&geometry.vertices), DescriptorResource::bufferUAV(&output) });
		}
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.dispatch((thread_count + 63) / 64, 1, 1);
		if (shade_hits)
		{
			if (cache_primary)
			{
				if (specular_)
				{
					transition(commands, { buffers.cached_hit_lighting }, State::kShaderResource, State::kCommon);
				}
				else
				{
					transition(commands, { &hit_cache->owners(), &hit_cache->entries() }, State::kUnorderedAccess, State::kCommon);
				}
			}
			if (lighting == LightingPass::kPrimaryWithBounces)
			{
				transition(commands, { buffers.bounce_paths }, State::kShaderResource, State::kCommon);
			}
			if (separate_sky)
			{
				transition(commands, { buffers.sky_irradiance }, State::kShaderResource, State::kCommon);
			}
			if (shade_specular)
			{
				transition(commands, { buffers.specular_weights }, State::kShaderResource, State::kCommon);
			}
			if (shade_screen_hits)
			{
				transition(commands, { active_primary.screen_hits }, State::kShaderResource, State::kCommon);
			}
			transition(commands, surface_inputs, State::kShaderResource, State::kCommon);
		}
		if (generate_bounce)
		{
			transition(commands, normal_inputs, State::kShaderResource, State::kCommon);
		}
		transition(commands, inputs, State::kShaderResource, State::kCommon);
		transition(commands, { &output }, State::kUnorderedAccess, State::kCommon);
		return !commands.hasDescriptorBindingFailure();
	};

	const auto trace_sky_at_hit = [&](uint32_t ray_count, IBuffer& rays, IBuffer& hits, uint32_t bounce_index, bool terminal = false)
	{
		PROFILE_GPU(commands, terminal ? "Terminal sky cache" : "Sky bounce");
		// Trace all samples for each hit together within the existing ray and scratch capacity.
		const uint32_t sample_count = terminal ? 1u : kSkySamplesPerHit;
		const uint32_t hits_per_batch = buffers.ray_capacity / sample_count;
		for (uint32_t first_hit = 0; first_hit < ray_count; first_hit += hits_per_batch)
		{
			const uint32_t hit_count = std::min(hits_per_batch, ray_count - first_hit);
			// The terminal path begins its single batch before entering this function.
			const bool cached = terminal || (use_sky_cache && sky_cache->beginBatch(commands, *sky.environment, false));
			const SkyRayConstants constants{
				pixel_count, first_hit, hit_count, frame.sample_offset, sample_count, geometry.distance, bounce_index,
				cached ? sky_cache->batch() : 0u, cached ? sky_cache->mask() : 0u, terminal ? 1u : 0u, specular_ ? 1u : 0u, sky_intensity
			};
			const auto dispatch_sky = [&](IPipelineState& pipeline, [[maybe_unused]] const char* label,
				std::initializer_list<IBuffer*> inputs, std::initializer_list<IBuffer*> outputs,
				std::initializer_list<DescriptorResource> bindings)
			{
				PROFILE_GPU(commands, label);
				transition(commands, inputs, State::kCommon, State::kShaderResource);
				if (cached && specular_)
				{
					transition(commands, { buffers.specular_weights }, State::kCommon, State::kShaderResource);
				}
				transition(commands, outputs, State::kCommon, State::kUnorderedAccess);
				commands.setPipelineState(pipeline);
				commands.setDescriptorSet(0, bindings);
				commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
				commands.dispatch((hit_count + 63) / 64, 1, 1);
				transition(commands, outputs, State::kUnorderedAccess, State::kCommon);
				if (cached && specular_)
				{
					transition(commands, { buffers.specular_weights }, State::kShaderResource, State::kCommon);
				}
				transition(commands, inputs, State::kShaderResource, State::kCommon);
				return !commands.hasDescriptorBindingFailure();
			};
			const auto primary_rays = ray_srv(rays);
			const auto primary_hits = hit_srv(hits);
			const auto weights = specular_ ? DescriptorResource::bufferSRV(buffers.specular_weights) : primary_hits;
			const auto vertices = DescriptorResource::bufferSRV(&geometry.vertices);
			const auto triangles = DescriptorResource::bufferSRV(&geometry.triangles);
			const auto materials = DescriptorResource::bufferSRV(&geometry.materials);
			const auto surface_vertices = DescriptorResource::bufferSRV(&geometry.surface_vertices);
			const auto sky_rays = DescriptorResource::bufferSRV(buffers.shadow_rays);
			const auto sky_hits = DescriptorResource::bufferSRV(buffers.sun_shadow_hits);
			const auto environment = DescriptorResource::textureSRV(sky.environment);
			IBuffer* output_buffer = terminal ? buffers.bounce_paths : buffers.sky_irradiance;
			const auto output = DescriptorResource::bufferUAV(output_buffer);
			const auto generated = DescriptorResource::bufferUAV(buffers.shadow_rays);
			if (cached)
			{
				IBuffer& owners = sky_cache->owners();
				IBuffer& keys = sky_cache->keys();
				IBuffer& lighting = sky_cache->lighting();
				if (!dispatch_sky(*sky_cache_pipelines_.claim, "Claim sky cache slots", { &rays, &hits, &geometry.vertices },
					{ &owners, &keys, &lighting }, { primary_rays, primary_hits, vertices, weights, DescriptorResource::bufferUAV(&owners),
						DescriptorResource::bufferUAV(&keys), DescriptorResource::bufferUAV(&lighting) }) ||
					!dispatch_sky(*sky_cache_pipelines_.generate, "Generate sky rays",
						{ &rays, &hits, &geometry.vertices, &geometry.triangles, &geometry.materials, &geometry.surface_vertices,
							&owners, &keys, &lighting }, { buffers.shadow_rays },
						{ primary_rays, primary_hits, vertices, triangles, materials, surface_vertices, DescriptorResource::bufferSRV(&owners),
							DescriptorResource::bufferSRV(&keys), DescriptorResource::bufferSRV(&lighting), weights, generated }))
				{
					return false;
				}
			}
			else if (!dispatch_sky(generate_sky_, "Generate sky rays",
				{ &rays, &hits, &geometry.vertices, &geometry.triangles, &geometry.materials, &geometry.surface_vertices }, { buffers.shadow_rays },
				{ primary_rays, primary_hits, vertices, triangles, materials, surface_vertices, generated }))
			{
				return false;
			}
			// Sky integration finishes before the direct sun trace reuses these buffers.
			const auto stage = terminal ? (specular_ ? ERayTraceStage::kSpecularBounce : ERayTraceStage::kGiBounce) : ERayTraceStage::kGiSky;
			if (!trace(commands, geometry.bvh, *buffers.shadow_rays, *buffers.sun_shadow_hits, hit_count * sample_count, false, stage))
			{
				return false;
			}
			if (cached)
			{
				IBuffer& owners = sky_cache->owners();
				IBuffer& keys = sky_cache->keys();
				IPipelineState& reduce = terminal ? *sky_cache_pipelines_.reduce_terminal : *sky_cache_pipelines_.reduce;
				if (!dispatch_sky(reduce, "Resolve sky cache",
					{ buffers.shadow_rays, buffers.sun_shadow_hits, &rays, &hits, &geometry.vertices, &owners, &keys },
					{ output_buffer, &sky_cache->lighting() }, { sky_rays, sky_hits, environment, primary_rays, primary_hits, vertices,
						DescriptorResource::bufferSRV(&owners), DescriptorResource::bufferSRV(&keys), weights, output,
						DescriptorResource::bufferUAV(&sky_cache->lighting()) }))
				{
					return false;
				}
			}
			else if (!dispatch_sky(reduce_sky_, "Reduce sky rays", { buffers.shadow_rays, buffers.sun_shadow_hits }, { buffers.sky_irradiance },
				{ sky_rays, sky_hits, environment, output }))
			{
				return false;
			}
		}
		return true;
	};

	const uint32_t shared_samples = primary ? std::min(rays_per_pixel, primary.ray_count / pixel_count) : 0u;
	AdaptiveRaySampling* frame_adaptive = primary.adaptive_samples;
	for (uint32_t first_sample = 0; first_sample < rays_per_pixel; first_sample += frame.sample_count)
	{
		const bool shared_batch = first_sample < shared_samples;
		IBuffer& rays = shared_batch ? *primary.rays : *buffers.rays;
		IBuffer& hits = shared_batch ? *primary.hits : *buffers.hits;
		const uint32_t remaining_samples = (shared_batch ? shared_samples : rays_per_pixel) - first_sample;
		frame.sample_count = std::min(rays_per_batch, remaining_samples);
		frame.sample_offset = sample_offset_ + first_sample;
		const uint32_t ray_count = pixel_count * frame.sample_count;
		active_primary = shared_batch ? SharedPrimaryRays{
			primary.rays, primary.hits, primary.first_ray + first_sample * pixel_count, ray_count, primary.from_sky
		} : SharedPrimaryRays{};
		if (shared_batch)
		{
			active_primary.screen_hits = primary.screen_hits;
			active_primary.adaptive_samples = primary.adaptive_samples;
		}
		if (shared_batch && first_sample == 0)
		{
			if (primary.bounce.ray_count == ray_count)
			{
				active_primary.bounce = primary.bounce;
			}
			if (primary.sun.ray_count == ray_count)
			{
				active_primary.sun = primary.sun;
			}
			if (primary.point.ray_count == ray_count)
			{
				active_primary.point = primary.point;
			}
		}
		const auto trace_shadows = [&](IBuffer& rays, IBuffer& hits, IBuffer& shadow_hits, bool trace_sun)
		{
			PROFILE_GPU(commands, trace_sun ? "Sun Shadow Rays" : "Point Shadow Rays");
			const SoftwareGiLightingConstants constants{ lights, 0u, ray_count, trace_sun ? 1u : 0u };
			const auto sun_stage = specular_ ? ERayTraceStage::kSpecularSun : ERayTraceStage::kGiSun;
			const auto point_stage = specular_ ? ERayTraceStage::kSpecularPoint : ERayTraceStage::kGiPoint;
			if (trace_sun && use_sun_csm)
			{
				IBuffer& csm_results = *buffers.sun_csm_results;
				ITexture& shadow_map = csm->getShadowMap();
				{
					PROFILE_GPU(commands, "Query CSM at hits");
					const auto inputs = { &rays, &hits, &geometry.vertices };
					const auto outputs = { buffers.shadow_rays, &csm_results };
					transition(commands, inputs, State::kCommon, State::kShaderResource);
					transition(commands, outputs, State::kCommon, State::kUnorderedAccess);
					commands.transitionTexture(shadow_map, State::kDepthWrite, State::kShaderResource);
					commands.setPipelineState(*csm_shadow_);
					commands.setDescriptorSet(0, { ray_srv(rays), hit_srv(hits), DescriptorResource::bufferSRV(&geometry.vertices),
						DescriptorResource::textureSRV(&shadow_map), DescriptorResource::bufferSRV(receiver_coverage),
						DescriptorResource::bufferUAV(buffers.shadow_rays), DescriptorResource::bufferUAV(&csm_results) });
					const SunShadowConstants csm_constants{ lights.sun_direction, ray_count, lights.sun_trace_distance,
						csm_depth_coverage, {}, csm->getSamplingConstants() };
					commands.setComputeRoot32BitConstants(1, sizeof(csm_constants) / sizeof(uint32_t), &csm_constants);
					commands.dispatch((ray_count + 63) / 64, 1, 1);
					commands.transitionTexture(shadow_map, State::kShaderResource, State::kDepthWrite);
					transition(commands, outputs, State::kUnorderedAccess, State::kCommon);
					transition(commands, inputs, State::kShaderResource, State::kCommon);
				}
				if (commands.hasDescriptorBindingFailure() ||
					!trace(commands, geometry.bvh, *buffers.shadow_rays, shadow_hits, ray_count, false, sun_stage, &csm_results))
				{
					return false;
				}
				PROFILE_GPU(commands, "Merge CSM and fallback hits");
				transition(commands, { &csm_results }, State::kCommon, State::kShaderResource);
				transition(commands, { &shadow_hits }, State::kCommon, State::kUnorderedAccess);
				commands.setPipelineState(*csm_merge_);
				commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&csm_results), DescriptorResource::bufferUAV(&shadow_hits) });
				commands.setComputeRoot32BitConstants(1, 1, &ray_count);
				commands.dispatch((ray_count + 63) / 64, 1, 1);
				transition(commands, { &shadow_hits }, State::kUnorderedAccess, State::kCommon);
				transition(commands, { &csm_results }, State::kShaderResource, State::kCommon);
				return !commands.hasDescriptorBindingFailure();
			}
			return record_shading(shadow_, "Generate shadow rays", *buffers.shadow_rays, ray_count, constants, rays, hits) &&
				trace(commands, geometry.bvh, *buffers.shadow_rays, shadow_hits, ray_count, false, trace_sun ? sun_stage : point_stage);
		};
		const auto trace_secondary_bounces = [&]
		{
			PROFILE_GPU(commands, merge_sky_bounces ? "Diffuse path bounces" : "Additional diffuse bounces");
			IBuffer* incoming_rays = &rays;
			IBuffer* incoming_hits = &hits;
			// A final segment can reach the environment after the last permitted surface hit.
			const uint32_t segment_count = bounce_count - 1 + (merge_sky_bounces ? 1u : 0u);
			const auto stage = specular_ ? ERayTraceStage::kSpecularBounce : ERayTraceStage::kGiBounce;
			for (uint32_t bounce = 1; bounce <= segment_count; ++bounce)
			{
				const uint32_t slot = (bounce - 1) % 2;
				const bool prepared = bounce == 1 && active_primary.bounce;
				const bool terminal_bounce = bounce == bounce_count;
				if (terminal_bounce && use_sky_cache && !prepared && sky_cache->beginBatch(commands, *sky.environment, true))
				{
					return trace_sky_at_hit(ray_count, *incoming_rays, *incoming_hits, bounce, true);
				}
				IBuffer& next_rays = prepared ? *active_primary.bounce.rays : *buffers.bounce_rays[slot];
				IBuffer& next_hits = prepared ? *active_primary.bounce.hits : *buffers.bounce_hits[slot];
				const BounceRayConstants ray_constants{ pixel_count, ray_count, frame.sample_offset, bounce };
				// The terminal segment contributes only environment radiance on a miss. No hit attributes are needed.
				const bool terminal_any_hit = terminal_bounce && !prepared;
				IBuffer& trace_hits = terminal_any_hit ? *buffers.sun_shadow_hits : next_hits;
				const BounceLightingConstants light_constants{ { lights, 0u, ray_count, 0u, bounce }, sky_intensity,
					merge_sky_bounces ? 1u : 0u, terminal_bounce ? 1u : 0u, terminal_any_hit ? 1u : 0u };
				if ((!prepared && (!record_shading(generate_bounce_, "Generate bounce rays", next_rays, ray_count, ray_constants, *incoming_rays,
						*incoming_hits, LightingPass::kGenerateBounce) ||
					!trace(commands, geometry.bvh, next_rays, trace_hits, ray_count, !terminal_any_hit, stage))) ||
					(separate_sky && !trace_sky_at_hit(ray_count, next_rays, next_hits, bounce)) ||
					(!terminal_bounce && lights.sun_shadows && !trace_shadows(next_rays, next_hits, *buffers.sun_shadow_hits, true)) ||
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
		const auto primary_stage = specular_ ? ERayTraceStage::kSpecularPrimary : ERayTraceStage::kGiPrimary;
		bool traced = shared_batch;
		if (!shared_batch)
		{
			active_primary = { &rays, &hits, 0, ray_count };
			active_primary.adaptive_samples = frame_adaptive;
			const bool allow_adaptive = frame_adaptive || (!primary && first_sample == 0);
			traced = generatePrimary(commands, camera, receivers, settings, active_primary, geometry.distance,
				frame.sample_offset, frame.sample_count, previous_fence, allow_adaptive) &&
				trace(commands, geometry.bvh, rays, hits, ray_count, true, primary_stage);
			frame_adaptive = active_primary.adaptive_samples;
		}
		const bool use_screen_hits = !specular_ && active_primary.screen_hits && receivers.diffuse_screen_source;
		used_screen_trace_ |= use_screen_hits;
		if (traced && use_screen_hits && settings.software_gi_reproject_hits && receivers.geometric_normal)
		{
			if (!screen_trace_initialized_)
			{
				screen_trace_ = DiffuseScreenTrace::create(device_);
				screen_trace_initialized_ = true;
			}
			if (screen_trace_)
			{
				commands.transitionTexture(receivers.depth, State::kDepthWrite, State::kShaderResource);
				transition(commands, { &rays }, State::kCommon, State::kUnorderedAccess);
				transition(commands, { &hits, &geometry.vertices }, State::kCommon, State::kShaderResource);
				screen_trace_->reproject(commands, camera, receivers.depth, *receivers.geometric_normal, rays, hits, geometry.vertices,
					*active_primary.screen_hits, buffers.width, buffers.height, active_primary.first_ray, ray_count);
				transition(commands, { &hits, &geometry.vertices }, State::kShaderResource, State::kCommon);
				transition(commands, { &rays }, State::kUnorderedAccess, State::kCommon);
				commands.transitionTexture(receivers.depth, State::kShaderResource, State::kDepthWrite);
			}
		}
		use_hit_cache = cache_ready && traced;
		if (use_hit_cache && specular_)
		{
			use_hit_cache = hit_cache->query(commands, rays, hits, geometry.vertices, *buffers.specular_weights, *buffers.cached_hit_lighting,
				active_primary.first_ray, ray_count);
		}
		used_hit_cache_ |= use_hit_cache;
		// Finish the secondary paths before reusing the sun visibility buffer for the first hit.
		const bool visibility_ready = traced && (!trace_bounces || trace_secondary_bounces()) &&
			(!separate_sky || trace_sky_at_hit(ray_count, rays, hits, 0)) &&
			(!lights.point_shadows || active_primary.point || trace_shadows(rays, hits, *buffers.shadow_hits, false)) &&
			(!lights.sun_shadows || active_primary.sun || trace_shadows(rays, hits, *buffers.sun_shadow_hits, true));
		const auto& view = camera.getViewMatrix();
		const auto signal = try_nrd ? denoiser : Method::kTemporalBilateral;
		const PixelLightingConstants lighting{ { lights, 0u, ray_count }, pixel_count, first_sample != 0 ? 1u : 0u,
			static_cast<uint32_t>(signal), view.m23, { view.m20, view.m21, view.m22 }, separate_sky ? sky_intensity : 0.0f,
			buffers.width, buffers.height, use_ssr_fallback ? 1u : 0u, use_screen_hits ? 1u : 0u, use_hit_cache ? hit_cache->mask() : 0u };
		IPipelineState& shade = use_hit_cache ? *(trace_bounces ? hit_cache_pipelines_.shade_with_bounces : hit_cache_pipelines_.shade)
			: (trace_bounces ? shade_with_bounces_ : shade_);
		const LightingPass pass = trace_bounces ? LightingPass::kPrimaryWithBounces : LightingPass::kPrimary;
		if (!visibility_ready || !record_shading(shade, "Shade hits", *buffers.radiance, pixel_count, lighting, rays, hits, pass))
		{
			device_.submitCommandList(commands);
			invalidateHistory();
			return false;
		}
	}
	if (frame_adaptive && !frame_adaptive->reconstruct(commands, *buffers.radiance))
	{
		device_.submitCommandList(commands);
		invalidateHistory();
		return false;
	}
	frame.sample_count = rays_per_pixel;
	const float screen_distance = used_screen_trace_
		? DiffuseScreenTrace::clampDistance(settings.ssgi_max_trace_distance, receivers.depth_pyramid) : 0.0f;
	const bool screen_hierarchy = used_screen_trace_ && receivers.depth_pyramid;
	const bool screen_reprojection = used_screen_trace_ && settings.software_gi_reproject_hits;
	const auto resolution = specular_ ? settings.software_specular_resolution : settings.software_gi_pixel_resolution;
	const uint32_t adaptive_block_size = frame_adaptive ? getAdaptiveRayBlockSize(resolution) : 1u;
	if (screen_distance != previous_screen_distance_ || screen_hierarchy != previous_screen_hierarchy_ ||
		screen_reprojection != previous_screen_reprojection_ || used_hit_cache_ != previous_hit_cache_ ||
		adaptive_block_size != previous_adaptive_block_size_)
	{
		use_history = false;
		frame.history_sample_limit = 0;
	}
	const uint32_t next = 1 - history_index_;
	using History = NrdDenoiser::History;
	const auto history = !use_history || previous_denoiser_ != denoiser ? History::kReset :
		(point_light_changed ? History::kResponsive : History::kContinue);
	const ITexture* filtered = try_nrd
		? selected.nrd->execute(commands, camera, receivers, *buffers.radiance, *buffers.surface[next], rays_per_pixel,
			history, previous_lights_, lights, settings.specular_anti_aliasing)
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
			DescriptorResource::textureUAV(*buffers.light[next]), DescriptorResource::textureUAV(*buffers.surface[next]) }, next))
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
	previous_shared_primary_ = primary.from_sky;
	previous_sky_cache_ = sky_cache_available;
	previous_adaptive_block_size_ = adaptive_block_size;
	previous_merge_sky_bounces_ = merge_sky_bounces;
	previous_sun_csm_ = settings.software_gi_sun_csm;
	previous_ssr_fallback_ = use_ssr_fallback;
	previous_ssr_hierarchical_ = use_ssr_fallback && receivers.ssr_hierarchical;
	previous_screen_distance_ = screen_distance;
	previous_screen_hierarchy_ = screen_hierarchy;
	previous_screen_reprojection_ = screen_reprojection;
	previous_hit_cache_ = used_hit_cache_;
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
	IPipelineState& generate_sky, IPipelineState& reduce_sky, SkyCachePipelines sky_cache_pipelines, HitCachePipelines hit_cache_pipelines,
	IPipelineState& history,
	IPipelineState& resolve, IPipelineState& composite, IPipelineState* csm_shadow, IPipelineState* csm_merge, bool specular)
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
	, sky_cache_pipelines_(sky_cache_pipelines)
	, hit_cache_pipelines_(hit_cache_pipelines)
	, history_(history)
	, resolve_(resolve)
	, composite_(composite)
	, csm_shadow_(csm_shadow)
	, csm_merge_(csm_merge)
	, specular_(specular)
{
}


bool SoftwareGiPixelTrace::resize(uint32_t width, uint32_t height, uint32_t ray_capacity, uint32_t bounce_segments, bool trace_sky,
	uint64_t previous_fence)
{
	if (buffers_ && buffers_->width == width && buffers_->height == height && buffers_->ray_capacity == ray_capacity &&
		(buffers_->bounce_paths != nullptr) == (bounce_segments != 0) && (buffers_->bounce_rays[1] != nullptr) == (bounce_segments > 1) &&
		(buffers_->sky_irradiance != nullptr) == trace_sky)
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
	next->rays = next->allocateRayBuffer(32, "PixelGiRays");
	next->hits = next->allocateRayBuffer(16, "PixelGiHits");
	next->shadow_rays = next->allocateRayBuffer(32, "PixelGiShadowRays");
	next->shadow_hits = next->allocateRayBuffer(4, "PixelGiShadowHits");
	next->sun_shadow_hits = next->allocateRayBuffer(4, "PixelGiSunShadowHits");
	next->radiance = next->allocateBuffer(size_t{width} * height * 16, 16, "PixelGiRadiance");
	next->light[0] = next->allocateTexture("PixelGiHistoryLight0");
	next->light[1] = next->allocateTexture("PixelGiHistoryLight1");
	next->surface[0] = next->allocateTexture("PixelGiHistorySurface0");
	next->surface[1] = next->allocateTexture("PixelGiHistorySurface1");
	if (!next->rays || !next->hits || !next->shadow_rays || !next->shadow_hits || !next->sun_shadow_hits || !next->radiance ||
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
	if (bounce_segments != 0)
	{
		next->bounce_rays[0] = next->allocateRayBuffer(32, "PixelGiBounceRays0");
		next->bounce_hits[0] = next->allocateRayBuffer(16, "PixelGiBounceHits0");
		next->bounce_paths = next->allocateRayBuffer(6 * sizeof(float), "PixelGiBouncePaths");
		if (!next->bounce_rays[0] || !next->bounce_hits[0] || !next->bounce_paths)
		{
			return false;
		}
		if (bounce_segments > 1)
		{
			next->bounce_rays[1] = next->allocateRayBuffer(32, "PixelGiBounceRays1");
			next->bounce_hits[1] = next->allocateRayBuffer(16, "PixelGiBounceHits1");
			if (!next->bounce_rays[1] || !next->bounce_hits[1])
			{
				return false;
			}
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
	ERayTraceStage stage, IBuffer* csm_results)
{
	[[maybe_unused]] const bool bounce = stage == ERayTraceStage::kGiBounce || stage == ERayTraceStage::kSpecularBounce;
	PROFILE_GPU(commands, closest ? "Trace closest hits" : (bounce ? "Trace terminal sky visibility" : "Trace shadow hits"));
	transition(commands, { &geometry, &rays, &hits }, State::kCommon, State::kUnorderedAccess);
	const bool success = tracer_.trace(commands, geometry, rays, hits, ray_count, closest, stage, 0, 0,
		ERayTraceStage::kSpecularPrimary, csm_results);
	transition(commands, { &geometry, &rays, &hits }, State::kUnorderedAccess, State::kCommon);
	return success;
}

}  // namespace render
