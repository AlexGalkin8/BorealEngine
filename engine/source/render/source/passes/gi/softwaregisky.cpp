#include "softwaregitraceinternal.hpp"


#include <engine/render/debug/gpuprofiler.h>

#include <algorithm>


namespace render {

using namespace pixelgi;


bool SoftwareGiPixelTrace::Execution::traceSkyAtHit(ICommandList& commands, IBuffer& rays, IBuffer& hits,
	uint32_t bounce_index, bool terminal)
{
	const uint32_t ray_count = active_primary.ray_count;
	PROFILE_GPU(commands, terminal ? "Terminal sky cache" : "Sky bounce");
	// Trace all samples for each hit together within the existing ray and scratch capacity.
	const uint32_t sky_samples = terminal ? 1u : kSkySamplesPerHit;
	const uint32_t hits_per_batch = buffers.ray_capacity / sky_samples;
	for (uint32_t first_hit = 0; first_hit < ray_count; first_hit += hits_per_batch)
	{
		const uint32_t hit_count = std::min(hits_per_batch, ray_count - first_hit);
		// The terminal path begins its single batch before entering this function.
		const bool cached = terminal || (use_sky_cache && sky_cache->beginBatch(commands, *sky.environment, false));
		const SkyRayConstants constants{
			config.pixel_count, first_hit, hit_count, sample_offset, sky_samples, geometry.distance, bounce_index,
			cached ? sky_cache->batch() : 0u, cached ? sky_cache->mask() : 0u, terminal ? 1u : 0u, owner.specular_ ? 1u : 0u, sky_intensity
		};
		const auto dispatch_sky = [&](IPipelineState& pipeline, [[maybe_unused]] const char* label,
			std::initializer_list<IBuffer*> inputs, std::initializer_list<IBuffer*> outputs,
			std::initializer_list<DescriptorResource> bindings)
		{
			PROFILE_GPU(commands, label);
			transition(commands, inputs, State::kCommon, State::kShaderResource);
			if (cached && owner.specular_)
			{
				transition(commands, { buffers.specular_weights }, State::kCommon, State::kShaderResource);
			}
			transition(commands, outputs, State::kCommon, State::kUnorderedAccess);
			commands.setPipelineState(pipeline);
			commands.setDescriptorSet(0, bindings);
			commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
			commands.dispatch((hit_count + 63) / 64, 1, 1);
			transition(commands, outputs, State::kUnorderedAccess, State::kCommon);
			if (cached && owner.specular_)
			{
				transition(commands, { buffers.specular_weights }, State::kShaderResource, State::kCommon);
			}
			transition(commands, inputs, State::kShaderResource, State::kCommon);
			return !commands.hasDescriptorBindingFailure();
		};
		const auto primary_rays = raySrv(rays);
		const auto primary_hits = hitSrv(hits);
		const auto weights = owner.specular_ ? DescriptorResource::bufferSRV(buffers.specular_weights) : primary_hits;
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
			if (!dispatch_sky(*owner.sky_cache_pipelines_.claim, "Claim sky cache slots", { &rays, &hits, &geometry.vertices },
				{ &owners, &keys, &lighting }, { primary_rays, primary_hits, vertices, weights, DescriptorResource::bufferUAV(&owners),
					DescriptorResource::bufferUAV(&keys), DescriptorResource::bufferUAV(&lighting) }) ||
				!dispatch_sky(*owner.sky_cache_pipelines_.generate, "Generate sky rays",
					{ &rays, &hits, &geometry.vertices, &geometry.triangles, &geometry.materials, &geometry.surface_vertices,
						&owners, &keys, &lighting }, { buffers.shadow_rays },
					{ primary_rays, primary_hits, vertices, triangles, materials, surface_vertices, DescriptorResource::bufferSRV(&owners),
						DescriptorResource::bufferSRV(&keys), DescriptorResource::bufferSRV(&lighting), weights, generated }))
			{
				return false;
			}
		}
		else if (!dispatch_sky(owner.generate_sky_, "Generate sky rays",
			{ &rays, &hits, &geometry.vertices, &geometry.triangles, &geometry.materials, &geometry.surface_vertices }, { buffers.shadow_rays },
			{ primary_rays, primary_hits, vertices, triangles, materials, surface_vertices, generated }))
		{
			return false;
		}
		// Sky integration finishes before the direct sun trace reuses these buffers.
		const auto stage = terminal ? (owner.specular_ ? ERayTraceStage::kSpecularBounce : ERayTraceStage::kGiBounce) : ERayTraceStage::kGiSky;
		if (!owner.trace(commands, geometry.bvh, *buffers.shadow_rays, *buffers.sun_shadow_hits, hit_count * sky_samples, false, stage))
		{
			return false;
		}
		if (cached)
		{
			IBuffer& owners = sky_cache->owners();
			IBuffer& keys = sky_cache->keys();
			IPipelineState& reduce = terminal ? *owner.sky_cache_pipelines_.reduce_terminal : *owner.sky_cache_pipelines_.reduce;
			if (!dispatch_sky(reduce, "Resolve sky cache",
				{ buffers.shadow_rays, buffers.sun_shadow_hits, &rays, &hits, &geometry.vertices, &owners, &keys },
				{ output_buffer, &sky_cache->lighting() }, { sky_rays, sky_hits, environment, primary_rays, primary_hits, vertices,
					DescriptorResource::bufferSRV(&owners), DescriptorResource::bufferSRV(&keys), weights, output,
					DescriptorResource::bufferUAV(&sky_cache->lighting()) }))
			{
				return false;
			}
		}
		else if (!dispatch_sky(owner.reduce_sky_, "Reduce sky rays", { buffers.shadow_rays, buffers.sun_shadow_hits }, { buffers.sky_irradiance },
			{ sky_rays, sky_hits, environment, output }))
		{
			return false;
		}
	}
	return true;
}

}  // namespace render
