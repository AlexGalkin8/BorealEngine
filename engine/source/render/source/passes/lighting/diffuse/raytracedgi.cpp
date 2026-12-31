#include "indirectdiffuse.hpp"
#include "raytracedgiinternal.hpp"

#include "adaptiveraysampling.hpp"
#include "diffusescreentrace.hpp"
#include "deferredrenderformats.hpp"
#include "interface/raytracing.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "rendergraph/rendergraph.hpp"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/log.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>

#include <algorithm>


namespace render {

using namespace pixelgi;


PrimaryScratch::PrimaryScratch(RenderGraph& graph, uint32_t pixels, uint32_t rays, bool adaptive, bool screen, bool specular)
{
	const auto create = [&](const char* name, uint32_t count, uint32_t stride)
	{
		return graph.createBuffer(name, { size_t(count) * stride, 0, stride, EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess }, EGpuMemoryGroup::kRayTracing);
	};
	if (adaptive) representatives = create("AdaptiveRayRepresentatives", pixels, 4);
	if (screen) screen_hits = create("DiffuseScreenHits", rays, 8);
	if (specular) weights = create("SoftwareSpecularWeights", pixels, 16);
}


void PrimaryScratch::write(RenderGraphBuilder& builder) const
{
	if (representatives) builder.write(*representatives);
	if (screen_hits) builder.write(*screen_hits);
	if (weights) builder.write(*weights);
}


void PrimaryScratch::read(RenderGraphBuilder& builder) const
{
	if (representatives) builder.read(*representatives);
	if (screen_hits) builder.read(*screen_hits);
	if (weights) builder.read(*weights);
}


void PrimaryScratch::appendTo(std::vector<GraphBufferHandle>& buffers) const
{
	if (representatives) buffers.push_back(*representatives);
	if (screen_hits) buffers.push_back(*screen_hits);
	if (weights) buffers.push_back(*weights);
}


void PrimaryScratch::bind(RenderGraphContext& context, AdaptiveRaySampling* adaptive, DiffuseScreenTrace* screen,
	uint32_t width, uint32_t height) const
{
	if (adaptive && representatives)
	{
		auto& buffer = context.getBuffer(*representatives);
		SET_RENDER_OBJECT_DEBUG_NAME(buffer, "AdaptiveRayRepresentatives");
		adaptive->bind(buffer, width, height);
	}
	if (screen && screen_hits)
	{
		auto& buffer = context.getBuffer(*screen_hits);
		SET_RENDER_OBJECT_DEBUG_NAME(buffer, "DiffuseScreenHits");
		screen->bind(buffer);
	}
}


void RayTracedGi::bindScratch(RenderGraphContext& context, const PrimaryScratch& scratch)
{
	if (scratch.screen_hits && !screen_trace_initialized_)
	{
		screen_trace_ = DiffuseScreenTrace::create(device_);
		screen_trace_initialized_ = true;
	}
	if (scratch.representatives && !adaptive_) adaptive_ = AdaptiveRaySampling::create(device_, specular_);
	scratch.bind(context, adaptive_.get(), screen_trace_.get(), buffers_->width, buffers_->height);
	if (scratch.weights)
	{
		buffers_->specular_weights = &context.getBuffer(*scratch.weights);
		SET_RENDER_OBJECT_DEBUG_NAME(*buffers_->specular_weights, "SoftwareSpecularWeights");
	}
}


UniqueTexture RayTracedGi::Buffers::allocateTexture(const char* name)
{
	ITexture::Desc desc{};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneLightingFormat;
	desc.unordered_access = true;
	auto texture = resources.createUniqueTexture(desc, EGpuMemoryGroup::kRayTracing);
	if (texture)
	{
		SET_RENDER_OBJECT_DEBUG_NAME(*texture, name);
	}
	return texture;
}


bool RayTracedGi::Buffers::ensureBilateralHistory()
{
	if (!surface[1])
	{
		auto previous_surface = allocateTexture("PixelGiHistorySurface1");
		auto first = allocateTexture("PixelGiHistoryLight0");
		auto second = allocateTexture("PixelGiHistoryLight1");
		if (!previous_surface || !first || !second) return false;
		surface[1] = std::move(previous_surface);
		light[0] = std::move(first);
		light[1] = std::move(second);
	}
	bilateral_lifetime.touch();
	return true;
}


std::unique_ptr<RayTracedGi> RayTracedGi::create(IRenderDevice& device, IRayTracing& tracer,
	IPipelineState& composite, bool specular, bool mesh_decals)
{
	enum class Cache { kNone, kSky, kHit, kBrdfHit, kLocal };
	auto& pipeline_states = device.getPipelineStateManager();
	bool incomplete = false;
	const auto compute = [&](const char* name, const wchar_t* define, uint32_t srv_count, uint32_t uav_count, uint32_t constants,
		LightingPass lighting = LightingPass::kNone, bool specular_variant = false, Cache cache = Cache::kNone)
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
		const bool brdf_samples = cache == Cache::kBrdfHit || cache == Cache::kLocal;
		const bool hit_cache = cache == Cache::kHit || brdf_samples;
		if (cache == Cache::kSky)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_SKY_CACHE", L"1");
		}
		if (lighting == LightingPass::kGenerateSharedBounce)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_HIT_LIGHTING_CACHE", L"1");
			desc.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kUAV, 0, 1, 3 } });
		}
		else if (lighting == LightingPass::kGenerateBrdfHit || lighting == LightingPass::kGenerateBrdfBounce)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_BRDF_BOUNCES", L"1");
			if (lighting == LightingPass::kGenerateBrdfHit) desc.shader_state.addDefine(L"SOFTWARE_GI_BRDF_CACHE", L"1");
			// Only reflections read t4 (receiver roughness) and optionally t5 (cached lighting).
			// Both generators use the same material registers at t6, t7 and t8+.
			desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
				DescriptorRange{ DescriptorType::kSRV, 0, srv_count - 2 }, DescriptorRange{ DescriptorType::kSRV, 6, 2 },
				DescriptorRange{ DescriptorType::kUAV, 0, uav_count } });
			desc.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
		}
		else if (lighting != LightingPass::kNone && lighting != LightingPass::kGenerateBounce)
		{
			desc.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
			desc.resource_layout_state[3] = RootParameter::makeDescriptorTable({
				DescriptorRange{ DescriptorType::kSRV, 0, specular_variant ? 6u : 3u, 2 } });
		}
		if (lighting == LightingPass::kContinueBrdf || lighting == LightingPass::kContinueBrdfSky)
		{
			const bool cached = lighting == LightingPass::kContinueBrdfSky;
			desc.shader_state.addDefine(L"SOFTWARE_GI_CONTINUE_BRDF", L"1");
			if (cached) desc.shader_state.addDefine(L"SOFTWARE_GI_BRDF_CACHE", L"1");
			desc.resource_layout_state[4] = RootParameter::makeDescriptorTable({
				DescriptorRange{ DescriptorType::kUAV, 1, cached ? 3u : 1u } });
		}
		if (lighting == LightingPass::kPrimaryWithBounces)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_ACCUMULATED_BOUNCES", L"1");
			if (brdf_samples) desc.shader_state.addDefine(L"SOFTWARE_GI_BRDF_CACHE", L"1");
			desc.resource_layout_state[4] = RootParameter::makeDescriptorTable({
				DescriptorRange{ DescriptorType::kSRV, 0, brdf_samples ? 2u : 1u, 1 } });
		}
		if (hit_cache)
		{
			desc.shader_state.addDefine(L"SOFTWARE_GI_HIT_LIGHTING_CACHE", L"1");
			if (cache == Cache::kLocal) desc.shader_state.addDefine(L"SOFTWARE_GI_LOCAL_SHARING", L"1");
		}
		// Local sharing reads the path record directly and never publishes to the specular cache.
		const bool cache_table = hit_cache && cache != Cache::kLocal;
		if (cache_table)
		{
			const uint32_t slot = lighting == LightingPass::kPrimaryWithBounces ? 5u : 4u;
			desc.resource_layout_state[slot] = RootParameter::makeDescriptorTable({
				DescriptorRange{ specular_variant ? DescriptorType::kSRV : DescriptorType::kUAV, 0, specular_variant ? 1u : 2u, 3 } });
		}
		const uint32_t decal_slot = meshDecalSlot(lighting, cache_table);
		if (mesh_decals && decal_slot)
		{
			ASSERT_MSG(desc.resource_layout_state.getNumRootParameters() == decal_slot, "Invalid mesh decal root slot");
			desc.shader_state.addDefine(L"BOREAL_RAY_MESH_DECALS", L"1");
			MeshDecalBindings::addLayout(desc.resource_layout_state, decal_slot);
		}
		auto* pipeline = pipeline_states.createPipelineState(desc);
		if (!pipeline) incomplete = true;
		return pipeline;
	};
	constexpr uint32_t kFrameConstants = sizeof(FrameConstants) / sizeof(uint32_t);
	constexpr uint32_t kLightConstants = sizeof(SoftwareGiLightingConstants) / sizeof(uint32_t);
	constexpr uint32_t kPixelLightConstants = sizeof(PixelLightingConstants) / sizeof(uint32_t);
	auto* generate = compute("lighting/diffuse/software_gi_pixel_history", L"SOFTWARE_GI_GENERATE_RAYS",
		specular ? 8u : 3u, specular ? 2u : 1u, kFrameConstants, LightingPass::kNone, specular);
	auto* shadow = compute("lighting/indirect/ray_generation", L"SOFTWARE_GI_SHADOW_RAYS", 3, 1, kLightConstants);
	auto* csm_shadow = compute("lighting/indirect/software_gi_sun_shadow", nullptr, 5, 2, sizeof(SunShadowConstants) / sizeof(uint32_t));
	auto* csm_merge = compute("lighting/indirect/software_gi_sun_shadow", L"SOFTWARE_GI_MERGE_SUN_SHADOW", 1, 1, 1);
	auto* shade = compute("lighting/indirect/hit_lighting", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants, LightingPass::kPrimary, specular);
	auto* generate_bounce =
		compute("lighting/indirect/ray_generation", L"SOFTWARE_GI_BOUNCE_RAYS", 6, 1, sizeof(BounceRayConstants) / sizeof(uint32_t),
			LightingPass::kGenerateBounce);
	auto* generate_brdf_bounce = compute("lighting/indirect/ray_generation", L"SOFTWARE_GI_BOUNCE_RAYS", specular ? 7u : 6u, 2,
		sizeof(BounceRayConstants) / sizeof(uint32_t), LightingPass::kGenerateBrdfBounce, specular);
	auto* shade_bounce = compute("lighting/indirect/hit_lighting", L"SOFTWARE_GI_BOUNCE_RADIANCE", 8, 1,
		sizeof(BounceLightingConstants) / sizeof(uint32_t), LightingPass::kBounce);
	auto* continue_brdf = compute("lighting/indirect/hit_lighting", L"SOFTWARE_GI_BOUNCE_RADIANCE", 8, 1,
		sizeof(BounceLightingConstants) / sizeof(uint32_t), LightingPass::kContinueBrdf);
	auto* continue_brdf_sky = compute("lighting/indirect/hit_lighting", L"SOFTWARE_GI_BOUNCE_RADIANCE", 8, 1,
		sizeof(BounceLightingConstants) / sizeof(uint32_t), LightingPass::kContinueBrdfSky);
	auto* shade_with_bounces = compute("lighting/indirect/hit_lighting", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
		LightingPass::kPrimaryWithBounces, specular);
	auto* shade_cached_bounces = compute("lighting/indirect/hit_lighting", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
		LightingPass::kPrimaryWithBounces, specular, Cache::kHit);
	const HitCachePipelines hit_cache{
		specular ? nullptr : compute("lighting/indirect/ray_generation", L"SOFTWARE_GI_BOUNCE_RAYS", 6, 1,
			sizeof(BounceRayConstants) / sizeof(uint32_t), LightingPass::kGenerateSharedBounce),
		compute("lighting/indirect/ray_generation", L"SOFTWARE_GI_BOUNCE_RAYS", specular ? 8u : 6u, specular ? 2u : 4u,
			sizeof(BounceRayConstants) / sizeof(uint32_t), LightingPass::kGenerateBrdfHit, specular),
		compute("lighting/indirect/hit_lighting", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
			LightingPass::kPrimary, specular, Cache::kHit),
		shade_cached_bounces,
		specular ? shade_cached_bounces : compute("lighting/indirect/hit_lighting", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
			LightingPass::kPrimaryWithBounces, false, Cache::kBrdfHit),
		specular ? nullptr : compute("lighting/indirect/hit_lighting", L"SOFTWARE_GI_PIXEL_RADIANCE", 8, 1, kPixelLightConstants,
			LightingPass::kPrimaryWithBounces, false, Cache::kLocal)
	};
	constexpr uint32_t kSkyConstants = sizeof(SkyBounceRayConstants) / sizeof(uint32_t);
	auto* generate_sky = compute("lighting/diffuse/software_gi_sky", L"SOFTWARE_GI_GENERATE_SKY_RAYS", 6, 1, kSkyConstants);
	auto* reduce_sky = compute("lighting/diffuse/software_gi_sky", nullptr, 3, 1, kSkyConstants);
	const SkyCachePipelines sky_cache{
		continue_brdf_sky,
		compute("lighting/diffuse/software_gi_sky", L"SOFTWARE_GI_CLAIM_SKY_CACHE", 4, 3, kSkyConstants, LightingPass::kNone, false, Cache::kSky),
		compute("lighting/diffuse/software_gi_sky", L"SOFTWARE_GI_GENERATE_SKY_RAYS", 10, 1, kSkyConstants, LightingPass::kNone, false, Cache::kSky),
		compute("lighting/diffuse/software_gi_sky", nullptr, 9, 2, kSkyConstants, LightingPass::kNone, false, Cache::kSky),
		compute("lighting/diffuse/software_gi_sky", L"SOFTWARE_GI_TERMINAL_SKY", 9, 2, kSkyConstants, LightingPass::kNone, false, Cache::kSky)
	};
	auto* history = compute("lighting/diffuse/software_gi_pixel_history", nullptr, 5, 2, kFrameConstants);

	GraphicsPipelineDesc desc{};
	desc.shader_state.shader_name = "lighting/diffuse/software_gi_pixel_resolve";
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
	if (!generate || !shadow || !shade || !generate_bounce || !generate_brdf_bounce || !shade_bounce || !shade_with_bounces ||
		!continue_brdf || !generate_sky || !reduce_sky || !history || !resolve)
	{
		LOG_WARNING("Ray Tracing", "{} unavailable because a required pipeline failed.", specular ? "Software Specular" : "Software GI");
		return nullptr;
	}
	if (incomplete)
	{
		LOG_WARNING("Ray Tracing", "{} will skip unavailable cache or CSM variants.", specular ? "Software Specular" : "Software GI");
	}
	auto trace = std::unique_ptr<RayTracedGi>(
		new RayTracedGi(device, tracer, *generate, *shadow, *shade, *generate_bounce, *generate_brdf_bounce,
			*shade_bounce, *shade_with_bounces, *continue_brdf,
			*generate_sky, *reduce_sky, sky_cache, hit_cache, *history, *resolve, composite, csm_shadow, csm_merge, specular));
	trace->incomplete_pipelines_ = incomplete;
	return trace;
}


RayTracedGi::TraceFrame RayTracedGi::layout(uint32_t pixel_count, const SoftwareGiLights& lights,
	const SoftwareGiSky& sky, const RenderPassSettings& settings, bool diffuse_active) const
{
	if (!pixel_count) return {};
	const uint32_t rays_per_pixel = specular_ ? 1 :
		std::clamp(settings.indirect_diffuse.rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel);
	const uint32_t rays_per_batch = raySamplesPerBatch(pixel_count, rays_per_pixel);
	const bool trace_sky = sky.active();
	// Both paths share the continuation budget. Standalone reflections stop at the first surface.
	const uint32_t bounce_count = diffuse_active && (trace_sky || lights.active())
		? std::clamp(settings.indirect_diffuse.bounces, kSoftwareGiMinDiffuseBounces, kSoftwareGiMaxDiffuseBounces) : 1u;
	const bool brdf_bounces = bounce_count > 1 && settings.indirect_diffuse.usesBrdfBounces();
	const bool merge_sky_bounces = trace_sky && (specular_ || brdf_bounces || settings.indirect_diffuse.merge_sky_bounces);
	const bool cache_sky = trace_sky && settings.ray_tracing.sky_bounce_cache && sky_cache_pipelines_.supports(brdf_bounces, merge_sky_bounces);
	return { pixel_count, rays_per_pixel, rays_per_batch, bounce_count, cache_sky, merge_sky_bounces, brdf_bounces };
}


bool RayTracedGi::prepareFrame(const SoftwareGiReceivers& receivers, const TraceFrame& config,
	const SoftwareGiSky& sky, const RenderPassSettings& settings, const SharedPrimaryRays& primary, uint64_t previous_fence)
{
	const auto resolution = specular_ ? settings.indirect_specular.resolution : settings.indirect_diffuse.resolution;
	const auto [trace_width, trace_height] = getSoftwareGiPixelTraceSize(receivers.depth.getWidth(), receivers.depth.getHeight(), resolution);
	const uint32_t pixel_count = trace_width * trace_height;
	if (!pixel_count || pixel_count != config.pixel_count || !receivers.geometric_normal || (specular_ && !sky.environment))
	{
		return false;
	}
	const auto& [pixels, rays_per_pixel, rays_per_batch, bounce_count, use_sky_cache, merge_sky_bounces, brdf_bounces] = config;
	const bool separate_sky = sky.active() && !merge_sky_bounces;
	const uint32_t ray_capacity = std::max(pixel_count * rays_per_batch, separate_sky ? kSkySamplesPerHit : 1u);
	if (!resize(trace_width, trace_height, ray_capacity, previous_fence))
	{
		return false;
	}
	const float screen_distance = !specular_ && receivers.diffuse_screen_source
		? DiffuseScreenTrace::clampDistance(settings.indirect_diffuse.ssgi_max_trace_distance, receivers.depth_pyramid) : 0.0f;
	const bool screen_hierarchy = screen_distance > 0.0f && receivers.depth_pyramid;
	const bool screen_reprojection = screen_distance > 0.0f && settings.indirect_diffuse.reproject_hits;
	if (previous_rays_per_pixel_ != rays_per_pixel || previous_shared_primary_ != primary.from_sky ||
		previous_brdf_bounces_ != brdf_bounces ||
		previous_bounce_count_ != bounce_count || previous_merge_sky_bounces_ != merge_sky_bounces ||
		previous_sun_csm_ != settings.ray_tracing.sun_csm || previous_ssr_fallback_ != (specular_ && receivers.ssr_hits != nullptr) ||
		previous_ssr_hierarchical_ != (specular_ && receivers.ssr_hits != nullptr && receivers.ssr_hierarchical) ||
		previous_screen_distance_ != screen_distance || previous_screen_hierarchy_ != screen_hierarchy ||
		previous_screen_reprojection_ != screen_reprojection || previous_adaptive_block_size_ != getAdaptiveRayBlockSize(resolution))
	{
		invalidateHistory();
	}
	return true;
}


bool RayTracedGi::generatePrimary(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	const RenderPassSettings& settings, SharedPrimaryRays& output, float distance, uint32_t sample_offset, uint32_t sample_count,
	bool allow_adaptive, uint32_t first_screen_hit)
{
	PROFILE_GPU(commands, "Generate rays");
	auto& buffers = *buffers_;
	output.screen_hits = nullptr;
	const bool use_screen_trace = !specular_ && receivers.diffuse_screen_source && screen_trace_;
	const auto resolution = specular_ ? settings.indirect_specular.resolution : settings.indirect_diffuse.resolution;
	const uint32_t adaptive_block_size = getAdaptiveRayBlockSize(resolution);
	const bool classify_adaptive = allow_adaptive && adaptive_block_size > 1 && !output.adaptive_samples && adaptive_;
	if (classify_adaptive) output.adaptive_samples = adaptive_.get();
	const auto& eye = camera.getPosition();
	const FrameConstants frame{
		camera.buildInverseViewProjection(eye), camera.getViewProjectionMatrix(), previous_view_projection_,
		buffers.width, buffers.height, sample_offset, 0, distance, sample_count, eye.x, eye.y, eye.z,
		settings.indirect_specular.anti_aliasing ? 1u : 0u,
		specular_ && receivers.ssr_hits ? 1u : 0u
	};
	commands.setPipelineState(generate_);
	const auto rays = DescriptorResource::bufferUAV(output.rays, output.first_ray, output.ray_count);
	if (specular_)
	{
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
			std::clamp(settings.indirect_diffuse.rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel);
		success = (!classify_adaptive || output.adaptive_samples->classify(commands, camera, receivers.depth, receivers.normal,
			*receivers.geometric_normal, sample_offset_ / frame_sample_count, adaptive_block_size, specular_ ? &receivers : nullptr)) &&
			output.adaptive_samples->mask(commands, *output.rays, output.first_ray, output.ray_count);
	}
	if (success && use_screen_trace)
	{
		success = screen_trace_->execute(commands, camera, receivers.depth, *receivers.geometric_normal, receivers.depth_pyramid,
			*output.rays, buffers.width, buffers.height, output.ray_count, settings.indirect_diffuse.ssgi_max_trace_distance, first_screen_hit);
		output.screen_hits = success ? screen_trace_->getHits() : nullptr;
	}
	return success && !commands.hasDescriptorBindingFailure();
}


bool RayTracedGi::preparePrimary(RenderGraphContext& context, const PrimaryScratch& scratch, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	const RayTracedGiGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
	const RenderPassSettings& settings, SharedPrimaryRays& output, uint64_t previous_fence)
{
	// Paired primaries are only scheduled when both software paths are active.
	const auto config = layout(output.ray_count, lights, sky, settings, true);
	if (!prepareFrame(receivers, config, sky, settings, output, previous_fence)) return false;
	bindScratch(context, scratch);
	return generatePrimary(context.commands, camera, receivers, settings, output, geometry.distance, sample_offset_, 1);
}


bool RayTracedGi::generateShadowRays(ICommandList& commands, const RayTracedGiGeometry& geometry,
	const SoftwareGiLights& lights, const SharedRayRange& input, const SharedRayRange& output, bool sun)
{
	PROFILE_GPU(commands, "Generate paired shadow rays");
	commands.setPipelineState(shadow_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(input.rays, input.first_ray, input.ray_count),
		DescriptorResource::bufferSRV(input.hits, input.first_ray, input.ray_count), DescriptorResource::bufferSRV(&geometry.vertices),
		DescriptorResource::bufferUAV(output.rays, output.first_ray, output.ray_count) });
	const SoftwareGiLightingConstants constants{ lights, 0u, input.ray_count, sun ? 1u : 0u };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.dispatch((input.ray_count + 63) / 64, 1, 1);
	return !commands.hasDescriptorBindingFailure();
}


bool RayTracedGi::addPasses(GiGraph& gi, SoftwareGiPass& software, const DiffusePrimaryBatches* batches)
{
	auto& targets = gi.targets;
	auto& graph = targets.graph;
	const auto& size = graph.getTexture(targets.depth)->desc;
	const auto& settings = gi.frame.passes;
	const auto resolution = specular_ ? settings.indirect_specular.resolution : settings.indirect_diffuse.resolution;
	const auto [width, height] = getSoftwareGiPixelTraceSize(size.width, size.height, resolution);
	const auto& sky = specular_ ? gi.frame.environment : gi.frame.sky;
	const auto lights = sky.isolate ? SoftwareGiLights{} : gi.frame.lights;
	// A failed diffuse pipeline leaves no GI producer. Plan standalone reflections exactly as for explicit SSGI.
	const auto config = layout(width * height, lights, sky, settings, !specular_ || gi.diffuse.has_value());
	if (!config.rays_per_batch) return false;
	const bool composite = !specular_ && !gi.frame.plan.show_indirect;
	const auto output = graph.createTexture(specular_ ? "SoftwareSpecularRadiance" : "SoftwareGiIndirect",
		{ size.width, size.height, 1, 1, kSceneLightingFormat, true }, EGpuMemoryGroup::kRayTracing);
	(specular_ ? gi.specular : gi.diffuse) = output;
	const auto& shared_buffers = specular_ ? gi.specular_buffers : gi.diffuse_buffers;
	const uint32_t shared = shared_buffers.empty() ? 0u :
		(!specular_ && gi.requested.share_primary_rays ? config.rays_per_pixel : 1u);
	const bool separate_sky = sky.active() && !config.merge_sky_bounces;
	const auto capacity = std::max(config.pixel_count * config.rays_per_batch, separate_sky ? kSkySamplesPerHit : 1u);
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	const auto radiance = graph.createBuffer("PixelGiRadiance", { size_t(config.pixel_count) * 16, 0, 16, usage }, EGpuMemoryGroup::kRayTracing);
	struct Scratch
	{
		GraphBufferHandle handle;
		IBuffer* Buffers::* binding;
		const char* name;
	};
	struct Work
	{
		std::vector<Scratch> scratch;
		std::optional<Execution> execution;
		bool success = false;
		uint32_t shared_samples = 0;
	};
	auto work = std::make_shared<Work>();
	const auto allocate = [&](IBuffer* Buffers::* binding, uint32_t stride, const char* name)
	{
		const auto handle = graph.createBuffer(name, { size_t(capacity) * stride, 0, stride, usage }, EGpuMemoryGroup::kRayTracing);
		work->scratch.push_back({ handle, binding, name });
	};
	allocate(&Buffers::shadow_rays, kRayStride, "PixelGiShadowRays");
	allocate(&Buffers::shadow_hits, kRayAnyHitStride, "PixelGiShadowHits");
	allocate(&Buffers::sun_shadow_hits, kRayAnyHitStride, "PixelGiSunShadowHits");
	if (config.bounce_count > 1 || config.merge_sky_bounces) allocate(&Buffers::bounce_paths, 24, "PixelGiBouncePaths");
	if (separate_sky) allocate(&Buffers::sky_irradiance, 16, "PixelGiSkyIrradiance");
	if (lights.sun_shadows && settings.ray_tracing.sun_csm && targets.shadow_coverage)
		allocate(&Buffers::sun_csm_results, 4, "PixelGiSunCsmResults");
	const bool cache_allowed = sky.allowsHitCache(settings);
	const bool local_cache = !specular_ && cache_allowed && hit_cache_pipelines_.supportsLocal(config.brdf_bounces, config.rays_per_pixel);
	const bool share = cache_allowed && gi.frame.sky == gi.frame.environment && gi.requested.trace_software_specular &&
		hit_cache_pipelines_.supportsSharing(config.brdf_bounces, config.segmentCount() != 0);
	gi.share_hit_lighting = share && (!specular_ || gi.share_hit_lighting);
	const bool cached_hits = local_cache || gi.share_hit_lighting;
	if (!specular_ && config.brdf_bounces && cached_hits)
		allocate(&Buffers::brdf_samples, 4, "BrdfCosineSamples");
	if (config.brdf_bounces && config.use_sky_cache)
		allocate(&Buffers::brdf_sky_sources, 4, "BrdfSkySources");
	if (specular_ && cached_hits)
		allocate(&Buffers::cached_hit_lighting, 16, "CachedSpecularHitLighting");

	const bool local = shared < config.rays_per_pixel;
	if (local)
	{
		allocate(&Buffers::local_rays, kRayStride, "Local primary rays");
		allocate(&Buffers::local_hits, kRayHitStride, "Local primary hits");
	}
	const PrimaryScratch local_primary(graph, config.pixel_count, capacity,
		local && !shared && getAdaptiveRayBlockSize(resolution) > 1,
		local && !specular_ && gi.requested.hybrid_diffuse, local && specular_);
	if (config.bounce_count > 1)
	{
		// Generation reads the previous ray while writing its successor. The next trace
		// starts only after generation has consumed the previous hit attributes.
		allocate(&Buffers::bounce_rays, kRayStride, "PixelGiBounceRays0");
		allocate(&Buffers::bounce_hits, kRayHitStride, "PixelGiBounceHits0");
		if (config.bounce_count > 2) allocate(&Buffers::alternate_bounce_rays, kRayStride, "PixelGiBounceRays1");
	}
	const auto readInputs = [&](RenderGraphBuilder& builder)
	{
		builder.when([this, &gi] { return specular_ ? gi.paths.trace_software_specular : gi.paths.use_software_gi; });
		gi.readReceivers(builder);
		if (targets.shadow_atlas) builder.read(*targets.shadow_atlas);
		if (targets.shadow_coverage) builder.read(*targets.shadow_coverage);
		if (specular_)
		{
			builder.read(targets.hdr);
			if (targets.reflection_response) builder.read(*targets.reflection_response);
			if (cached_hits) builder.read(*gi.diffuse);
		}
		for (auto handle : shared_buffers) builder.read(handle);
	};
	const auto accessScratch = [&](RenderGraphBuilder& builder, bool read, bool write)
	{
		const auto access = [&](GraphBufferHandle handle)
		{
			if (read) builder.read(handle);
			if (write) builder.write(handle);
		};
		for (const auto& slot : work->scratch) access(slot.handle);
	};
	const uint32_t segments = config.segmentCount();
	for (uint32_t first = 0; first < config.rays_per_pixel;)
	{
		const auto batch = graph.createValue("Primary hits");
		const auto end = first < shared ? shared : config.rays_per_pixel;
		const auto count = std::min(config.rays_per_batch, end - first);
		const bool defer_screen = batches && first + count < config.rays_per_pixel;
		const uint32_t screen_offset = batches ? first * config.pixel_count : 0u;
		if (batches)
		{
			// The first window was declared with the optional paired specular tail.
			if (first && !batches->add_sky(first)) return false;
			if (!defer_screen && !batches->add_deferred()) return false;
		}
		const auto updateBatch = [&](RenderGraphBuilder& builder)
		{
			builder.read(batch);
			builder.write(batch);
			if (first >= shared && local_primary.weights) builder.read(*local_primary.weights);
			readInputs(builder);
			accessScratch(builder, true, true);
		};
		if (!graph.addPass(specular_ ? "Indirect Specular" : "Indirect Diffuse/Surface Lighting", [&](RenderGraphBuilder& builder)
		{
			readInputs(builder);
			if (first >= shared)
			{
				if (first > shared) local_primary.read(builder);
				local_primary.write(builder);
			}
			if (first < shared)
			{
				builder.write(*gi.rays);
				builder.write(*gi.hits);
				(specular_ ? gi.specular_scratch : gi.diffuse_scratch)->write(builder);
			}
			if (first) builder.read(radiance);
			accessScratch(builder, false, true);
			builder.write(batch);
		}, [=, this, &gi, &software, &settings, &sky](RenderGraphContext& context)
		{
			if (!first)
			{
				software.used_this_frame_ = true;
				used_screen_trace_ = used_hit_cache_ = false;
				auto geometry = software.getTraceGeometry();
				auto lighting = lights;
				lighting.sun_trace_distance = geometry.distance;
				auto primary = specular_ ? gi.frame.paired.specular : gi.primary();
				// The paired sky producer only generates rays. Its hits become valid at sky resolve.
				if (gi.requested.share_primary_rays && !gi.frame.sky_result.primary) primary = {};
				// Scene preparation can reject diffuse GI after graph declaration, e.g. for a flat mesh.
				// Keep the allocated scratch and use the standalone reflection layout for this frame.
				const bool standalone = specular_ && gi.paths.shouldLimitSpecularBounces(config.bounce_count);
				const auto active = standalone ? layout(config.pixel_count, lights, sky, settings, false) : config;
				if (!prepareFrame(*gi.receivers, active, sky, settings, primary, software.last_use_)) return;
				const bool shared_cache = gi.share_hit_lighting && gi.specular && gi.paths.trace_software_specular;
				auto* hit_cache = software.prepareHitCache(specular_, lighting, sky, shared_cache, local_cache, geometry.version);
				work->shared_samples = primary ? shared : 0;
				auto& execution = work->execution.emplace(Execution{ *this, *buffers_, active, gi.frame.camera, *gi.receivers,
					geometry, lighting, sky, settings, primary, software.last_use_, software.sky_bounce_cache_, hit_cache, gi.targets.mesh_decals });
				execution.prepareSun();
				execution.prepareFilter();
				work->success = true;
				buffers_->sun_csm_results = nullptr;
				buffers_->cached_hit_lighting = nullptr;
				buffers_->brdf_samples = nullptr;
				buffers_->brdf_sky_sources = nullptr;
			}
			// A later sky window failed. Never reuse the previous window's hits.
			if (first && work->shared_samples && gi.requested.share_primary_rays && !gi.frame.sky_result.primary)
				work->success = false;
			if (!work->success) return;
			auto& execution = *work->execution;
			for (auto& slot : work->scratch)
			{
				auto& buffer = context.getBuffer(slot.handle);
				execution.buffers.*slot.binding = &buffer;
				SET_RENDER_OBJECT_DEBUG_NAME(buffer, slot.name);
			}
			if (first >= shared) bindScratch(context, local_primary);
			else if (!work->shared_samples)
			{
				// The shared producer failed. Its ranges are already large enough for a local batch.
				buffers_->local_rays = &context.getBuffer(*gi.rays);
				buffers_->local_hits = &context.getBuffer(*gi.hits);
				bindScratch(context, *(specular_ ? gi.specular_scratch : gi.diffuse_scratch));
			}
			execution.defer_screen_lighting = defer_screen;
			execution.screen_hit_offset = screen_offset;
			if (!first) execution.beginCaches(context.commands);
			work->success = execution.prepareBatch(context.commands, first, work->shared_samples, count);
		})) return false;

		for (uint32_t bounce = 1; bounce <= segments; ++bounce)
		{
			if (!graph.addPass(specular_ ? "Specular bounce" : "Diffuse bounce", [&](RenderGraphBuilder& builder)
			{
				updateBatch(builder);
				if (targets.mesh_decals) targets.mesh_decals->read(graph, builder);
			}, [work, bounce](RenderGraphContext& context)
			{
				if (work->success && bounce <= work->execution->config.segmentCount())
					work->success = work->execution->traceBounce(context.commands, bounce);
			})) return false;
		}
		if (!graph.addPass(specular_ ? "Specular visibility" : "Diffuse visibility", updateBatch, [work](RenderGraphContext& context)
		{
			work->success = work->success && work->execution->traceVisibility(context.commands);
		})) return false;
		if (!graph.addPass(specular_ ? "Specular shading" : "Diffuse shading", [&](RenderGraphBuilder& builder)
		{
			builder.read(batch);
			readInputs(builder);
			if (targets.mesh_decals) targets.mesh_decals->read(graph, builder);
			if (!defer_screen && targets.ssgi_source && !specular_) builder.read(*targets.ssgi_source);
			if (first >= shared) local_primary.read(builder);
			accessScratch(builder, true, false);
			if (first) builder.read(radiance);
			builder.write(radiance);
		}, [work, radiance, first](RenderGraphContext& context)
		{
			if (!work->success) return;
			auto& execution = *work->execution;
			execution.buffers.radiance = &context.getBuffer(radiance);
			SET_RENDER_OBJECT_DEBUG_NAME(*execution.buffers.radiance, "PixelGiRadiance");
			work->success = execution.shadePrimary(context.commands, first != 0);
		})) return false;
		first += count;
	}

	const auto filtered = graph.createValue(specular_ ? "Filtered specular history" : "Filtered diffuse history");
	if (!graph.addPass(specular_ ? "Specular filter" : "Diffuse filter", [&](RenderGraphBuilder& builder)
	{
		readInputs(builder);
		builder.read(radiance);
		if (getAdaptiveRayBlockSize(resolution) > 1) builder.write(radiance);
		if (local_primary.representatives) builder.read(*local_primary.representatives);
		builder.write(filtered);
	}, [work, radiance, raw = gi.frame.plan.view == EDebugRenderView::kSoftwareGiRaw](RenderGraphContext& context)
	{
		if (!work->success) return;
		auto& execution = *work->execution;
		if (execution.frame_adaptive)
			work->success = execution.frame_adaptive->reconstruct(context.commands, context.getBuffer(radiance));
		work->success = work->success && execution.filter(context.commands, raw);
	})) return false;

	const auto finish = [this, work, &gi, &software](ITexture& texture)
	{
		if (!work->execution) return;
		auto& execution = *work->execution;
		for (auto& slot : work->scratch) execution.buffers.*slot.binding = nullptr;
		execution.buffers.radiance = nullptr;
		if (!work->success)
		{
			invalidateHistory();
			return;
		}
		execution.commitHistory();
		(specular_ ? gi.specular_result : gi.frame.software_output) = &texture;
		if (!specular_ && execution.hit_cache && execution.hit_cache->publishesEntries() && usedHitCache())
		{
			software.cached_hit_lights_ = execution.lights;
			software.cached_hit_sky_ = execution.sky;
			software.cached_hit_geometry_version_ = execution.geometry.version;
			software.hit_lighting_cache_ready_ = true;
		}
	};
	if (!graph.addPass(specular_ ? "Specular resolve" : "Diffuse resolve", [&](RenderGraphBuilder& builder)
	{
		readInputs(builder);
		builder.read(filtered);
		builder.write(output, State::kRenderTarget);
	}, [this, work, output, composite, finish](RenderGraphContext& context)
	{
		auto& result = context.getTexture(output);
		SET_RENDER_OBJECT_DEBUG_NAME(result, specular_ ? "SoftwareSpecularRadiance" : "SoftwareGiIndirect");
		work->success = work->success && work->execution->resolve(context.commands, result);
		if (!composite) finish(result);
	})) return false;

	if (composite)
	{
		const auto hdr = targets.hdr;
		if (!graph.addPass("Diffuse composite", [&](RenderGraphBuilder& builder)
		{
			builder.when([&gi] { return gi.paths.use_software_gi; });
			builder.read(output, State::kShaderResource);
			builder.read(hdr);
			builder.write(hdr);
		}, [work, output, hdr, finish](RenderGraphContext& context)
		{
			auto& result = context.getTexture(output);
			work->success = work->success && work->execution->composite(context.commands, result, &context.getTexture(hdr));
			finish(result);
		})) return false;
	}
	return graph.markOutput(output);
}


void RayTracedGi::recordSubmission(FenceValue fence)
{
	denoiser_.recordSubmission(fence);
	if (!buffers_ || !fence) return;

	auto& releases = device_.getResourceManager().deferredReleases();
	if (const auto last = buffers_->lifetime.recordSubmission(fence))
	{
		releases.retire(std::move(buffers_), last);
		invalidateHistory();
	}
	else if (const auto last_bilateral = buffers_->bilateral_lifetime.recordSubmission(fence))
	{
		for (auto& light : buffers_->light) releases.retire(std::move(light), last_bilateral);
		// NRD may still have written the second surface for this submission's resolve.
		releases.retire(std::move(buffers_->surface[1]), fence);
		history_index_ = 0;
	}
}


void RayTracedGi::invalidateHistory()
{
	history_valid_ = false;
	sample_offset_ = 0;
}


RayTracedGi::~RayTracedGi() = default;


RayTracedGi::RayTracedGi(IRenderDevice& device, IRayTracing& tracer, IPipelineState& generate,
	IPipelineState& shadow, IPipelineState& shade, IPipelineState& generate_bounce, IPipelineState& generate_brdf_bounce,
	IPipelineState& shade_bounce, IPipelineState& shade_with_bounces, IPipelineState& continue_brdf,
	IPipelineState& generate_sky, IPipelineState& reduce_sky, SkyCachePipelines sky_cache_pipelines, HitCachePipelines hit_cache_pipelines,
	IPipelineState& history,
	IPipelineState& resolve, IPipelineState& composite, IPipelineState* csm_shadow, IPipelineState* csm_merge, bool specular)
	: device_(device)
	, tracer_(tracer)
	, generate_(generate)
	, shadow_(shadow)
	, shade_(shade)
	, generate_bounce_(generate_bounce)
	, generate_brdf_bounce_(generate_brdf_bounce)
	, shade_bounce_(shade_bounce)
	, shade_with_bounces_(shade_with_bounces)
	, continue_brdf_(continue_brdf)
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
	, denoiser_(specular ? Denoiser::Signal::kSpecular : Denoiser::Signal::kDiffuse)
{
}


bool RayTracedGi::resize(uint32_t width, uint32_t height, uint32_t ray_capacity, uint64_t previous_fence)
{
	if (buffers_ && buffers_->width == width && buffers_->height == height)
	{
		buffers_->ray_capacity = ray_capacity;
		buffers_->lifetime.touch();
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
	next->lifetime.touch();
	next->surface[0] = next->allocateTexture("PixelGiHistorySurface0");
	if (!next->surface[0])
	{
		return false;
	}
	device_.getResourceManager().deferredReleases().retire(std::move(buffers_), previous_fence);
	buffers_ = std::move(next);
	history_index_ = 0;
	invalidateHistory();
	return true;
}


bool RayTracedGi::trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count, bool closest,
	ERayTraceStage stage, IBuffer* csm_results)
{
	[[maybe_unused]] const bool bounce = stage == ERayTraceStage::kGiBounce || stage == ERayTraceStage::kSpecularBounce;
	PROFILE_GPU(commands, closest ? "Trace closest hits" : (bounce ? "Trace terminal sky visibility" : "Trace shadow hits"));
	return traceRayBatch(tracer_, commands, geometry, rays, hits, ray_count, closest, stage, 0,
		ERayTraceStage::kSpecularPrimary, csm_results);
}

}  // namespace render
