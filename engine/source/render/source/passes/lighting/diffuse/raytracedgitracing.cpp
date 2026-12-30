#include "raytracedgiinternal.hpp"

#include "adaptiveraysampling.hpp"
#include "diffusescreentrace.hpp"
#include "hitlightingcache.hpp"
#include "interface/renderdevice.h"

#include <engine/render/debug/gpuprofiler.h>
#include <engine/scene/camera.h>

#include <algorithm>
#include <cmath>


namespace render {

using namespace pixelgi;

namespace {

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

}  // namespace


void RayTracedGi::Execution::prepareSun()
{
	csm = lights.sun_shadows && owner.csm_shadow_ && owner.csm_merge_ ? receivers.sun_shadow : nullptr;
	receiver_coverage = csm ? csm->getReceiverCoverage() : nullptr;
	csm_depth_coverage = receiver_coverage ? getSunDepthCoverage(csm->getSamplingConstants(), geometry.bounds) : 0u;
}


void RayTracedGi::Execution::beginCaches(ICommandList& commands)
{
	cache_ready = hit_cache && (owner.specular_ ? buffers.cached_hit_lighting != nullptr : hit_cache->begin(commands));
	// BRDF hits can reuse visibility while still tracing their own GGX continuation.
	use_sky_cache = config.use_sky_cache && (config.brdf_bounces || !owner.specular_ || !cache_ready) &&
		sky_cache.prepare(owner.device_.getResourceManager(), config.brdf_bounces);
	if (owner.previous_hit_cache_ != cache_ready)
	{
		use_history = false;
		history_sample_limit = 0;
	}
}


DescriptorResource RayTracedGi::Execution::raySrv(IBuffer& rays) const
{
	return &rays == active_primary.rays ? DescriptorResource::bufferSRV(&rays, active_primary.first_ray, active_primary.ray_count)
		: DescriptorResource::bufferSRV(&rays);
}


DescriptorResource RayTracedGi::Execution::hitSrv(IBuffer& hits) const
{
	return &hits == active_primary.hits ? DescriptorResource::bufferSRV(&hits, active_primary.first_ray, active_primary.ray_count)
		: DescriptorResource::bufferSRV(&hits);
}


template<typename Constants>
bool RayTracedGi::Execution::recordShading(ICommandList& commands, IPipelineState& pipeline,
	[[maybe_unused]] const char* label, IBuffer& output, uint32_t thread_count, const Constants& constants,
	IBuffer& rays, IBuffer& hits, LightingPass lighting, IBuffer* continuation)
{
	PROFILE_GPU(commands, label);
	const bool primary_lighting = lighting == LightingPass::kPrimary || lighting == LightingPass::kPrimaryWithBounces;
	const bool paired_point = primary_lighting && active_primary.point;
	const bool paired_sun = primary_lighting && active_primary.sun;
	const auto point_hits = paired_point
		? DescriptorResource::bufferSRV(active_primary.point.hits, active_primary.point.first_ray, active_primary.point.ray_count)
		: DescriptorResource::bufferSRV(buffers.shadow_hits);
	const auto sun_hits = paired_sun
		? DescriptorResource::bufferSRV(active_primary.sun.hits, active_primary.sun.first_ray, active_primary.sun.ray_count)
		: DescriptorResource::bufferSRV(buffers.sun_shadow_hits);
	const bool share_paths = lighting == LightingPass::kGenerateSharedBounce;
	const bool cached_brdf = lighting == LightingPass::kGenerateBrdfHit;
	const bool sample_brdf = cached_brdf || lighting == LightingPass::kGenerateBrdfBounce;
	const bool generate_bounce = share_paths || sample_brdf || lighting == LightingPass::kGenerateBounce;
	const bool shade_hits = lighting != LightingPass::kNone && !generate_bounce;
	const bool shade_specular = owner.specular_ && primary_lighting;
	const bool shade_screen_hits = primary_lighting && use_screen_hits;
	const bool cache_primary = primary_lighting && use_hit_cache;
	commands.setPipelineState(pipeline);
	if (shade_hits)
	{
		commands.setDescriptorSet(0, { raySrv(rays), hitSrv(hits),
			DescriptorResource::bufferSRV(&geometry.vertices), DescriptorResource::bufferSRV(&geometry.triangles),
			point_hits, sun_hits,
			DescriptorResource::bufferSRV(&geometry.materials), DescriptorResource::bufferSRV(&geometry.surface_vertices),
			DescriptorResource::bufferUAV(&output) });
		commands.setDescriptorSet(2, geometry.textures);
		// Keep the root table valid when sky evaluation is disabled in the shader.
		const auto sky_irradiance = DescriptorResource::bufferSRV(separate_sky ? buffers.sky_irradiance : &hits);
		if (shade_specular)
		{
			commands.setDescriptorSet(3, { sky_irradiance, DescriptorResource::textureSRV(sky.environment),
				DescriptorResource::bufferSRV(buffers.specular_weights),
				DescriptorResource::textureSRV(use_ssr_fallback ? receivers.ssr_hits : &receivers.specular),
				DescriptorResource::textureSRV(use_ssr_fallback ? receivers.ssr_source_lighting : &receivers.specular),
				DescriptorResource::textureSRV(receivers.specular_response ? receivers.specular_response : &receivers.specular) });
		}
		else if (lighting == LightingPass::kBounce || continuation)
		{
			// A continuation writes the sky representative indices. Only the terminal resolve reads them.
			const auto sources = !continuation && buffers.brdf_sky_sources
				? DescriptorResource::bufferSRV(buffers.brdf_sky_sources) : hitSrv(hits);
			commands.setDescriptorSet(3, { sky_irradiance,
				DescriptorResource::textureSRV(sky.environment ? sky.environment : &receivers.base_color), sources });
			if (lighting == LightingPass::kContinueBrdfSky)
			{
				commands.setDescriptorSet(4, { DescriptorResource::bufferUAV(continuation), DescriptorResource::bufferUAV(&sky_cache.owners()),
					DescriptorResource::bufferUAV(buffers.brdf_sky_sources) });
			}
			else if (continuation)
			{
				commands.setDescriptorSet(4, { DescriptorResource::bufferUAV(continuation) });
			}
		}
		else
		{
			const auto screen_hits = shade_screen_hits
				? DescriptorResource::bufferSRV(active_primary.screen_hits, 0, screen_hit_offset + active_primary.ray_count)
				: hitSrv(hits);
			const auto* source = shade_screen_hits && !defer_screen_lighting ? receivers.diffuse_screen_source : &receivers.base_color;
			commands.setDescriptorSet(3, { sky_irradiance, screen_hits, DescriptorResource::textureSRV(source) });
		}
		if (lighting == LightingPass::kPrimaryWithBounces)
		{
			const auto paths = DescriptorResource::bufferSRV(buffers.bounce_paths);
			if (cache_primary && !owner.specular_)
			{
				const auto samples = config.brdf_bounces ? DescriptorResource::bufferSRV(buffers.brdf_samples) : hitSrv(hits);
				commands.setDescriptorSet(4, { paths, samples });
			}
			else
			{
				commands.setDescriptorSet(4, { paths });
			}
		}
		if (cache_primary)
		{
			const uint32_t slot = lighting == LightingPass::kPrimaryWithBounces ? 5u : 4u;
			if (owner.specular_)
			{
				commands.setDescriptorSet(slot, { DescriptorResource::bufferSRV(buffers.cached_hit_lighting) });
			}
			else if (!hit_cache->publishesEntries())
			{
				commands.setDescriptorSet(slot, { DescriptorResource::bufferUAV(&hit_cache->owners()) });
			}
			else
			{
				commands.setDescriptorSet(slot, { DescriptorResource::bufferUAV(&hit_cache->owners()),
					DescriptorResource::bufferUAV(&hit_cache->entries()) });
			}
		}
	}
	else if (sample_brdf)
	{
		// Receiver roughness is only read for the first segment of a specular path.
		const auto weights = owner.specular_ ? DescriptorResource::bufferSRV(buffers.specular_weights) : hitSrv(hits);
		const auto vertices = DescriptorResource::bufferSRV(&geometry.vertices);
		const auto triangles = DescriptorResource::bufferSRV(&geometry.triangles);
		const auto materials = DescriptorResource::bufferSRV(&geometry.materials);
		const auto surfaces = DescriptorResource::bufferSRV(&geometry.surface_vertices);
		const auto generated = DescriptorResource::bufferUAV(&output);
		const auto paths = DescriptorResource::bufferUAV(buffers.bounce_paths);
		if (cached_brdf)
		{
			const auto cached = owner.specular_ ? DescriptorResource::bufferSRV(buffers.cached_hit_lighting) : hitSrv(hits);
			commands.setDescriptorSet(0, { raySrv(rays), hitSrv(hits), vertices, triangles, weights, cached, materials, surfaces,
				generated, paths, DescriptorResource::bufferUAV(&hit_cache->owners()), DescriptorResource::bufferUAV(buffers.brdf_samples) });
		}
		else
		{
			commands.setDescriptorSet(0, { raySrv(rays), hitSrv(hits), vertices, triangles, weights, materials, surfaces, generated, paths });
		}
		commands.setDescriptorSet(2, geometry.textures);
	}
	else if (generate_bounce)
	{
		commands.setDescriptorSet(0, { raySrv(rays), hitSrv(hits), DescriptorResource::bufferSRV(&geometry.vertices),
			DescriptorResource::bufferSRV(&geometry.triangles), DescriptorResource::bufferSRV(&geometry.materials),
			DescriptorResource::bufferSRV(&geometry.surface_vertices), DescriptorResource::bufferUAV(&output) });
		if (share_paths)
		{
			commands.setDescriptorSet(2, { DescriptorResource::bufferUAV(&hit_cache->owners()) });
		}
	}
	else
	{
		commands.setDescriptorSet(0, { raySrv(rays), hitSrv(hits),
			DescriptorResource::bufferSRV(&geometry.vertices), DescriptorResource::bufferUAV(&output) });
	}
	const uint32_t decal_slot = meshDecalSlot(lighting, cache_primary);
	if (decals && decal_slot && !decals->bindCompute(commands, decal_slot)) return false;
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.dispatch((thread_count + 63) / 64, 1, 1);
	if (sample_brdf || continuation || (lighting == LightingPass::kBounce && config.brdf_bounces))
	{
		// Order throughput and accumulated radiance updates across successive segments.
		commands.bufferUavBarrier(*buffers.bounce_paths);
	}
	if (share_paths || (lighting == LightingPass::kGenerateBrdfHit && !owner.specular_))
	{
		commands.bufferUavBarrier(hit_cache->owners());
	}
	return !commands.hasDescriptorBindingFailure();
}


bool RayTracedGi::Execution::traceShadows(ICommandList& commands, IBuffer& rays, IBuffer& hits,
	IBuffer& shadow_hits, bool trace_sun)
{
	const uint32_t ray_count = active_primary.ray_count;
	PROFILE_GPU(commands, trace_sun ? "Sun Shadow Rays" : "Point Shadow Rays");
	const SoftwareGiLightingConstants constants{ lights, 0u, ray_count, trace_sun ? 1u : 0u };
	const auto sun_stage = owner.specular_ ? ERayTraceStage::kSpecularSun : ERayTraceStage::kGiSun;
	const auto point_stage = owner.specular_ ? ERayTraceStage::kSpecularPoint : ERayTraceStage::kGiPoint;
	if (trace_sun && csm_depth_coverage && buffers.sun_csm_results)
	{
		IBuffer& csm_results = *buffers.sun_csm_results;
		ITexture& shadow_map = csm->getShadowMap();
		{
			PROFILE_GPU(commands, "Query CSM at hits");
			commands.setPipelineState(*owner.csm_shadow_);
			commands.setDescriptorSet(0, { raySrv(rays), hitSrv(hits), DescriptorResource::bufferSRV(&geometry.vertices),
				DescriptorResource::textureSRV(&shadow_map), DescriptorResource::bufferSRV(receiver_coverage),
				DescriptorResource::bufferUAV(buffers.shadow_rays), DescriptorResource::bufferUAV(&csm_results) });
			const SunShadowConstants csm_constants{ lights.sun_direction, ray_count, lights.sun_trace_distance,
				csm_depth_coverage, {}, csm->getSamplingConstants() };
			commands.setComputeRoot32BitConstants(1, sizeof(csm_constants) / sizeof(uint32_t), &csm_constants);
			commands.dispatch((ray_count + 63) / 64, 1, 1);
		}
		if (commands.hasDescriptorBindingFailure() ||
			!owner.trace(commands, geometry.bvh, *buffers.shadow_rays, shadow_hits, ray_count, false, sun_stage, &csm_results))
		{
			return false;
		}
		PROFILE_GPU(commands, "Merge CSM and fallback hits");
		commands.setPipelineState(*owner.csm_merge_);
		commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&csm_results), DescriptorResource::bufferUAV(&shadow_hits) });
		commands.setComputeRoot32BitConstants(1, 1, &ray_count);
		commands.dispatch((ray_count + 63) / 64, 1, 1);
		return !commands.hasDescriptorBindingFailure();
	}
	return recordShading(commands, owner.shadow_, "Generate shadow rays", *buffers.shadow_rays, ray_count, constants, rays, hits) &&
		owner.trace(commands, geometry.bvh, *buffers.shadow_rays, shadow_hits, ray_count, false, trace_sun ? sun_stage : point_stage);
}


bool RayTracedGi::Execution::traceBounce(ICommandList& commands, uint32_t bounce)
{
	const uint32_t ray_count = active_primary.ray_count;
	PROFILE_GPU(commands, config.merge_sky_bounces ? "Diffuse path bounces" : "Additional diffuse bounces");
	IBuffer* const bounce_rays[] = { buffers.bounce_rays, buffers.alternate_bounce_rays };
	IBuffer* incoming_rays = bounce == 1 ? active_primary.rays : bounce_rays[bounce % 2];
	IBuffer* incoming_hits = bounce == 1 ? active_primary.hits : buffers.bounce_hits;
	const auto stage = owner.specular_ ? ERayTraceStage::kSpecularBounce : ERayTraceStage::kGiBounce;
	const uint32_t slot = (bounce - 1) % 2;
	const bool terminal_bounce = bounce == config.bounce_count;
	const bool cached_sky = terminal_bounce && use_sky_cache && config.brdf_bounces;
	if (terminal_bounce && use_sky_cache && !config.brdf_bounces && sky_cache.beginBatch(commands, *sky.environment, true))
	{
		return traceSkyAtHit(commands, *incoming_rays, *incoming_hits, bounce, true);
	}
	// Terminal shading reads only rays and any-hit flags. Bind the incoming hits as an unused SRV.
	IBuffer& next_rays = terminal_bounce ? *buffers.shadow_rays : *bounce_rays[slot];
	IBuffer& next_hits = terminal_bounce ? *incoming_hits : *buffers.bounce_hits;

	// Full BRDF paths emit the next ray while shading each secondary surface.
	if (!config.brdf_bounces || bounce == 1)
	{
		const BounceRayConstants ray_constants{ config.pixel_count, ray_count, sample_offset, bounce,
			owner.specular_ && bounce == 1 ? 1u : 0u, 1.0f / static_cast<float>(buffers.height),
			share_bounce_paths ? 1u : 0u, geometry.distance };
		auto* generator = &owner.generate_bounce_;
		auto pass = LightingPass::kGenerateBounce;
		if (config.brdf_bounces && use_hit_cache)
		{
			generator = owner.hit_cache_pipelines_.generate_cached_brdf;
			pass = LightingPass::kGenerateBrdfHit;
		}
		else if (config.brdf_bounces)
		{
			generator = &owner.generate_brdf_bounce_;
			pass = LightingPass::kGenerateBrdfBounce;
		}
		else if (bounce == 1 && share_bounce_paths)
		{
			generator = owner.hit_cache_pipelines_.generate_bounce;
			pass = LightingPass::kGenerateSharedBounce;
		}
		if (!recordShading(commands, *generator, "Generate bounce rays", next_rays, ray_count, ray_constants, *incoming_rays, *incoming_hits, pass))
			return false;
	}

	// The terminal segment contributes only environment radiance on a miss. No hit attributes are needed.
	IBuffer& trace_hits = terminal_bounce ? *buffers.sun_shadow_hits : next_hits;
	if (!owner.trace(commands, geometry.bvh, next_rays, trace_hits, ray_count, !terminal_bounce, stage) ||
		(separate_sky && !traceSkyAtHit(commands, next_rays, next_hits, bounce)) ||
		(!terminal_bounce && lights.point_shadows && !traceShadows(commands, next_rays, next_hits, *buffers.shadow_hits, false)) ||
		(!terminal_bounce && lights.sun_shadows && !traceShadows(commands, next_rays, next_hits, *buffers.sun_shadow_hits, true)))
	{
		return false;
	}

	const BounceLightingConstants light_constants{ { lights, 0u, ray_count, 0u, bounce }, sky_intensity,
		config.merge_sky_bounces ? 1u : 0u, terminal_bounce ? 1u : 0u, config.brdf_bounces ? 1u : 0u, cached_sky ? 1u : 0u,
		config.pixel_count, sample_offset };
	if (config.brdf_bounces && bounce < config.segmentCount())
	{
		// Shadow tests have consumed the scratch rays. The terminal segment reuses their storage.
		const bool to_sky = bounce + 1 == config.bounce_count;
		if (to_sky && use_sky_cache)
		{
			sky_cache.finishFrame();
			use_sky_cache = commands.clearBufferUavUint(sky_cache.owners(), 0);
			if (use_sky_cache) commands.bufferUavBarrier(sky_cache.owners());
		}
		const bool share = to_sky && use_sky_cache;
		auto& shader = share ? *owner.sky_cache_pipelines_.continue_brdf : owner.continue_brdf_;
		const auto pass = share ? LightingPass::kContinueBrdfSky : LightingPass::kContinueBrdf;
		auto* continuation = to_sky ? buffers.shadow_rays : bounce_rays[bounce % 2];
		return recordShading(commands, shader, "Shade and generate bounce rays", *buffers.bounce_paths, ray_count, light_constants,
			next_rays, next_hits, pass, continuation);
	}
	return recordShading(commands, owner.shade_bounce_, "Shade bounce hits", *buffers.bounce_paths, ray_count, light_constants,
		next_rays, next_hits, LightingPass::kBounce);
}


bool RayTracedGi::Execution::prepareBatch(ICommandList& commands, uint32_t first_sample, uint32_t shared_samples, uint32_t count)
{
	const bool shared_batch = first_sample < shared_samples;
	IBuffer& rays = shared_batch ? *primary.rays : *buffers.local_rays;
	IBuffer& hits = shared_batch ? *primary.hits : *buffers.local_hits;
	sample_count = count;
	sample_offset = owner.sample_offset_ + first_sample;
	const uint32_t ray_count = config.pixel_count * sample_count;
	active_primary = shared_batch ? SharedPrimaryRays{
		primary.rays, primary.hits, primary.first_ray, ray_count, primary.from_sky
	} : SharedPrimaryRays{};
	if (shared_batch)
	{
		active_primary.screen_hits = primary.screen_hits;
		active_primary.adaptive_samples = primary.adaptive_samples;
	}
	if (shared_batch && first_sample == 0)
	{
		if (primary.sun.ray_count == ray_count)
		{
			active_primary.sun = primary.sun;
		}
		if (primary.point.ray_count == ray_count)
		{
			active_primary.point = primary.point;
		}
	}
	const auto primary_stage = owner.specular_ ? ERayTraceStage::kSpecularPrimary : ERayTraceStage::kGiPrimary;
	bool traced = shared_batch;
	if (!shared_batch)
	{
		active_primary = { &rays, &hits, 0, ray_count };
		active_primary.adaptive_samples = frame_adaptive;
		const bool allow_adaptive = frame_adaptive || (!primary && first_sample == 0);
		traced = owner.generatePrimary(commands, camera, receivers, settings, active_primary, geometry.distance,
			sample_offset, sample_count, allow_adaptive, screen_hit_offset) &&
			owner.trace(commands, geometry.bvh, rays, hits, ray_count, true, primary_stage);
		frame_adaptive = active_primary.adaptive_samples;
	}
	if (!traced)
	{
		return false;
	}

	use_screen_hits = !owner.specular_ && active_primary.screen_hits && receivers.diffuse_screen_source;
	owner.used_screen_trace_ |= use_screen_hits;
	if (use_screen_hits && settings.indirect_diffuse.reproject_hits && receivers.geometric_normal)
	{
		reprojectHits(commands);
	}
	use_hit_cache = cache_ready;
	if (use_hit_cache && owner.specular_)
	{
		use_hit_cache = hit_cache->query(commands, rays, hits, geometry.vertices, *buffers.specular_weights, *buffers.cached_hit_lighting,
			active_primary.first_ray, ray_count);
	}
	// Owner indices address this batch. Multiple samples keep independent paths and can span batches.
	share_bounce_paths = use_hit_cache && !owner.specular_ && (config.brdf_bounces || owner.hit_cache_pipelines_.generate_bounce) &&
		config.bounce_count > 1 && config.rays_per_pixel == 1 && !use_screen_hits;
	owner.used_hit_cache_ |= use_hit_cache;
	return true;
}


void RayTracedGi::Execution::reprojectHits(ICommandList& commands)
{
	IBuffer& rays = *active_primary.rays;
	IBuffer& hits = *active_primary.hits;
	const uint32_t ray_count = active_primary.ray_count;
	if (!owner.screen_trace_initialized_)
	{
		owner.screen_trace_ = DiffuseScreenTrace::create(owner.device_);
		owner.screen_trace_initialized_ = true;
	}
	if (owner.screen_trace_)
	{
		owner.screen_trace_->reproject(commands, camera, receivers.depth, *receivers.geometric_normal, rays, hits, geometry.vertices,
			*active_primary.screen_hits, buffers.width, buffers.height, active_primary.first_ray, ray_count, screen_hit_offset);
	}
}


bool RayTracedGi::Execution::traceVisibility(ICommandList& commands)
{
	IBuffer& rays = *active_primary.rays;
	IBuffer& hits = *active_primary.hits;
	// Finish the secondary paths before reusing the visibility buffers for the first hit.
	return (!separate_sky || traceSkyAtHit(commands, rays, hits, 0)) &&
		(!lights.point_shadows || active_primary.point || traceShadows(commands, rays, hits, *buffers.shadow_hits, false)) &&
		(!lights.sun_shadows || active_primary.sun || traceShadows(commands, rays, hits, *buffers.sun_shadow_hits, true));
}


bool RayTracedGi::Execution::shadePrimary(ICommandList& commands, bool accumulate)
{
	IBuffer& rays = *active_primary.rays;
	IBuffer& hits = *active_primary.hits;
	const uint32_t ray_count = active_primary.ray_count;
	const auto& view = camera.getViewMatrix();
	const auto signal = owner.denoiser_.rayMethod();
	const PixelLightingConstants lighting{ { lights, 0u, ray_count }, config.pixel_count, accumulate ? 1u : 0u,
		static_cast<uint32_t>(signal), view.m23, { view.m20, view.m21, view.m22 }, separate_sky ? sky_intensity : 0.0f,
		buffers.width, buffers.height, use_ssr_fallback ? 1u : 0u, use_screen_hits ? 1u : 0u, use_hit_cache ? hit_cache->mask() : 0u,
		share_bounce_paths ? 1u : 0u, config.brdf_bounces ? 1u : 0u, sky_intensity,
		screen_hit_offset, defer_screen_lighting ? 1u : 0u };
	auto* shade = trace_bounces ? &owner.shade_with_bounces_ : &owner.shade_;
	if (use_hit_cache)
	{
		const auto& pipelines = owner.hit_cache_pipelines_;
		shade = trace_bounces ? pipelines.shade_with_bounces : pipelines.shade;
		if (!hit_cache->publishesEntries()) shade = pipelines.shade_local;
	}
	const LightingPass pass = trace_bounces ? LightingPass::kPrimaryWithBounces : LightingPass::kPrimary;
	return recordShading(commands, *shade, "Shade hits", *buffers.radiance, config.pixel_count, lighting, rays, hits, pass);
}


}  // namespace render
