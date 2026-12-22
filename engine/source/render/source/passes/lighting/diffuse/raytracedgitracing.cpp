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
	if (csm_depth_coverage && !buffers.sun_csm_results)
	{
		buffers.sun_csm_results = buffers.allocateRayBuffer(sizeof(uint32_t), "PixelGiSunCsmResults");
	}
}


void RayTracedGi::Execution::beginCaches(ICommandList& commands)
{
	const bool cache_pipelines_ready = owner.hit_cache_pipelines_.shade && owner.hit_cache_pipelines_.shade_with_bounces;
	if (hit_cache && cache_pipelines_ready && owner.specular_ && !buffers.cached_hit_lighting)
	{
		buffers.cached_hit_lighting = buffers.allocateRayBuffer(sizeof(float) * 4, "CachedSpecularHitLighting");
	}
	cache_ready = hit_cache && cache_pipelines_ready &&
		(owner.specular_ ? buffers.cached_hit_lighting != nullptr : hit_cache->begin(commands));
	// The full hit lighting cache already supplies sky radiance for its accepted specular hits.
	// For the sparse remainder the extra sky cache passes cost more than the avoided terminal rays.
	use_sky_cache = config.use_sky_cache && !(owner.specular_ && cache_ready);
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
	IBuffer& rays, IBuffer& hits, LightingPass lighting)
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
	const bool shade_specular = owner.specular_ && shade_hits && lighting != LightingPass::kBounce;
	const bool shade_screen_hits = primary_lighting && use_screen_hits;
	const bool cache_primary = primary_lighting && use_hit_cache;
	transition(commands, inputs, State::kCommon, State::kShaderResource);
	transition(commands, { &output }, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(pipeline);
	if (shade_hits)
	{
		transition(commands, surface_inputs, State::kCommon, State::kShaderResource);
		commands.setDescriptorSet(0, { raySrv(rays), hitSrv(hits),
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
				: hitSrv(hits);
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
			if (owner.specular_)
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
		commands.setDescriptorSet(0, { raySrv(rays), hitSrv(hits), DescriptorResource::bufferSRV(&geometry.vertices),
			DescriptorResource::bufferSRV(&geometry.triangles), DescriptorResource::bufferSRV(&geometry.materials),
			DescriptorResource::bufferSRV(&geometry.surface_vertices), DescriptorResource::bufferUAV(&output) });
	}
	else
	{
		commands.setDescriptorSet(0, { raySrv(rays), hitSrv(hits),
			DescriptorResource::bufferSRV(&geometry.vertices), DescriptorResource::bufferUAV(&output) });
	}
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.dispatch((thread_count + 63) / 64, 1, 1);
	if (shade_hits)
	{
		if (cache_primary)
		{
			if (owner.specular_)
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
			const auto inputs = { &rays, &hits, &geometry.vertices };
			const auto outputs = { buffers.shadow_rays, &csm_results };
			transition(commands, inputs, State::kCommon, State::kShaderResource);
			transition(commands, outputs, State::kCommon, State::kUnorderedAccess);
			commands.requireTextureState(shadow_map, State::kShaderResource);
			commands.setPipelineState(*owner.csm_shadow_);
			commands.setDescriptorSet(0, { raySrv(rays), hitSrv(hits), DescriptorResource::bufferSRV(&geometry.vertices),
				DescriptorResource::textureSRV(&shadow_map), DescriptorResource::bufferSRV(receiver_coverage),
				DescriptorResource::bufferUAV(buffers.shadow_rays), DescriptorResource::bufferUAV(&csm_results) });
			const SunShadowConstants csm_constants{ lights.sun_direction, ray_count, lights.sun_trace_distance,
				csm_depth_coverage, {}, csm->getSamplingConstants() };
			commands.setComputeRoot32BitConstants(1, sizeof(csm_constants) / sizeof(uint32_t), &csm_constants);
			commands.dispatch((ray_count + 63) / 64, 1, 1);
			transition(commands, outputs, State::kUnorderedAccess, State::kCommon);
			transition(commands, inputs, State::kShaderResource, State::kCommon);
		}
		if (commands.hasDescriptorBindingFailure() ||
			!owner.trace(commands, geometry.bvh, *buffers.shadow_rays, shadow_hits, ray_count, false, sun_stage, &csm_results))
		{
			return false;
		}
		PROFILE_GPU(commands, "Merge CSM and fallback hits");
		transition(commands, { &csm_results }, State::kCommon, State::kShaderResource);
		transition(commands, { &shadow_hits }, State::kCommon, State::kUnorderedAccess);
		commands.setPipelineState(*owner.csm_merge_);
		commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&csm_results), DescriptorResource::bufferUAV(&shadow_hits) });
		commands.setComputeRoot32BitConstants(1, 1, &ray_count);
		commands.dispatch((ray_count + 63) / 64, 1, 1);
		transition(commands, { &shadow_hits }, State::kUnorderedAccess, State::kCommon);
		transition(commands, { &csm_results }, State::kShaderResource, State::kCommon);
		return !commands.hasDescriptorBindingFailure();
	}
	return recordShading(commands, owner.shadow_, "Generate shadow rays", *buffers.shadow_rays, ray_count, constants, rays, hits) &&
		owner.trace(commands, geometry.bvh, *buffers.shadow_rays, shadow_hits, ray_count, false, trace_sun ? sun_stage : point_stage);
}


bool RayTracedGi::Execution::traceSecondaryBounces(ICommandList& commands, IBuffer& rays, IBuffer& hits)
{
	const uint32_t ray_count = active_primary.ray_count;
	PROFILE_GPU(commands, config.merge_sky_bounces ? "Diffuse path bounces" : "Additional diffuse bounces");
	IBuffer* incoming_rays = &rays;
	IBuffer* incoming_hits = &hits;
	// A final segment can reach the environment after the last permitted surface hit.
	const uint32_t segment_count = config.bounce_count - 1 + (config.merge_sky_bounces ? 1u : 0u);
	const auto stage = owner.specular_ ? ERayTraceStage::kSpecularBounce : ERayTraceStage::kGiBounce;
	for (uint32_t bounce = 1; bounce <= segment_count; ++bounce)
	{
		const uint32_t slot = (bounce - 1) % 2;
		const bool terminal_bounce = bounce == config.bounce_count;
		if (terminal_bounce && use_sky_cache && sky_cache->beginBatch(commands, *sky.environment, true))
		{
			return traceSkyAtHit(commands, *incoming_rays, *incoming_hits, bounce, true);
		}
		// The terminal sky cache path above uses the shadow batch and needs no extra ray pair.
		auto& batch = buffers.bounces[slot];
		if (!RayBatchBuffers::prepare(batch, owner.device_, previous_fence, buffers.ray_capacity, true,
			slot ? "PixelGiBounceRays1" : "PixelGiBounceRays0", slot ? "PixelGiBounceHits1" : "PixelGiBounceHits0"))
		{
			return false;
		}
		IBuffer& next_rays = *batch->rays;
		IBuffer& next_hits = *batch->hits;
		const BounceRayConstants ray_constants{ config.pixel_count, ray_count, sample_offset, bounce };
		// The terminal segment contributes only environment radiance on a miss. No hit attributes are needed.
		IBuffer& trace_hits = terminal_bounce ? *buffers.sun_shadow_hits : next_hits;
		const BounceLightingConstants light_constants{ { lights, 0u, ray_count, 0u, bounce }, sky_intensity,
			config.merge_sky_bounces ? 1u : 0u, terminal_bounce ? 1u : 0u };
		if (!recordShading(commands, owner.generate_bounce_, "Generate bounce rays", next_rays, ray_count, ray_constants, *incoming_rays,
			*incoming_hits, LightingPass::kGenerateBounce) ||
			!owner.trace(commands, geometry.bvh, next_rays, trace_hits, ray_count, !terminal_bounce, stage) ||
			(separate_sky && !traceSkyAtHit(commands, next_rays, next_hits, bounce)) ||
			(!terminal_bounce && lights.sun_shadows && !traceShadows(commands, next_rays, next_hits, *buffers.sun_shadow_hits, true)) ||
			!recordShading(commands, owner.shade_bounce_, "Shade bounce hits", *buffers.bounce_paths, ray_count, light_constants, next_rays,
				next_hits, LightingPass::kBounce))
		{
			return false;
		}
		incoming_rays = &next_rays;
		incoming_hits = &next_hits;
	}
	return true;
}


bool RayTracedGi::Execution::prepareBatch(ICommandList& commands, uint32_t first_sample, uint32_t shared_samples)
{
	const bool shared_batch = first_sample < shared_samples;
	// A partial shared batch may still need local storage for later samples.
	auto& local = buffers.local_primary;
	if (!shared_batch && !RayBatchBuffers::prepare(local, owner.device_, previous_fence, buffers.ray_capacity, true,
		owner.specular_ ? "SoftwareSpecularRays" : "PixelGiRays", owner.specular_ ? "SoftwareSpecularHits" : "PixelGiHits"))
	{
		return false;
	}
	IBuffer& rays = shared_batch ? *primary.rays : *local->rays;
	IBuffer& hits = shared_batch ? *primary.hits : *local->hits;
	const uint32_t remaining_samples = (shared_batch ? shared_samples : config.rays_per_pixel) - first_sample;
	sample_count = std::min(config.rays_per_batch, remaining_samples);
	sample_offset = owner.sample_offset_ + first_sample;
	const uint32_t ray_count = config.pixel_count * sample_count;
	active_primary = shared_batch ? SharedPrimaryRays{
		primary.rays, primary.hits, primary.first_ray + first_sample * config.pixel_count, ray_count, primary.from_sky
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
			sample_offset, sample_count, previous_fence, allow_adaptive) &&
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
		commands.requireTextureState(receivers.depth, State::kShaderResource);
		transition(commands, { &rays }, State::kCommon, State::kUnorderedAccess);
		transition(commands, { &hits, &geometry.vertices }, State::kCommon, State::kShaderResource);
		owner.screen_trace_->reproject(commands, camera, receivers.depth, *receivers.geometric_normal, rays, hits, geometry.vertices,
			*active_primary.screen_hits, buffers.width, buffers.height, active_primary.first_ray, ray_count);
		transition(commands, { &hits, &geometry.vertices }, State::kShaderResource, State::kCommon);
		transition(commands, { &rays }, State::kUnorderedAccess, State::kCommon);
	}
}


bool RayTracedGi::Execution::shadePrimary(ICommandList& commands, bool accumulate)
{
	IBuffer& rays = *active_primary.rays;
	IBuffer& hits = *active_primary.hits;
	const uint32_t ray_count = active_primary.ray_count;
	// Finish the secondary paths before reusing the sun visibility buffer for the first hit.
	const bool visibility_ready = (!trace_bounces || traceSecondaryBounces(commands, rays, hits)) &&
		(!separate_sky || traceSkyAtHit(commands, rays, hits, 0)) &&
		(!lights.point_shadows || active_primary.point || traceShadows(commands, rays, hits, *buffers.shadow_hits, false)) &&
		(!lights.sun_shadows || active_primary.sun || traceShadows(commands, rays, hits, *buffers.sun_shadow_hits, true));
	const auto& view = camera.getViewMatrix();
	const auto signal = owner.denoiser_.rayMethod();
	const PixelLightingConstants lighting{ { lights, 0u, ray_count }, config.pixel_count, accumulate ? 1u : 0u,
		static_cast<uint32_t>(signal), view.m23, { view.m20, view.m21, view.m22 }, separate_sky ? sky_intensity : 0.0f,
		buffers.width, buffers.height, use_ssr_fallback ? 1u : 0u, use_screen_hits ? 1u : 0u, use_hit_cache ? hit_cache->mask() : 0u };
	IPipelineState& shade = use_hit_cache ? *(trace_bounces ? owner.hit_cache_pipelines_.shade_with_bounces : owner.hit_cache_pipelines_.shade)
		: (trace_bounces ? owner.shade_with_bounces_ : owner.shade_);
	const LightingPass pass = trace_bounces ? LightingPass::kPrimaryWithBounces : LightingPass::kPrimary;
	return visibility_ready && recordShading(commands, shade, "Shade hits", *buffers.radiance, config.pixel_count, lighting, rays, hits, pass);
}


bool RayTracedGi::Execution::traceBatches(ICommandList& commands)
{
	const uint32_t shared_samples = primary ? std::min(config.rays_per_pixel, primary.ray_count / config.pixel_count) : 0u;
	for (uint32_t first_sample = 0; first_sample < config.rays_per_pixel; first_sample += sample_count)
	{
		if (!prepareBatch(commands, first_sample, shared_samples) || !shadePrimary(commands, first_sample != 0))
		{
			return false;
		}
	}
	return !frame_adaptive || frame_adaptive->reconstruct(commands, *buffers.radiance);
}

}  // namespace render
