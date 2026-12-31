#include "raytracedgiinternal.hpp"

#include "diffusescreentrace.hpp"
#include "interface/renderdevice.h"

#include <engine/render/debug/gpuprofiler.h>
#include <engine/scene/camera.h>


namespace render {

using namespace pixelgi;

namespace {

bool canReprojectSun(const SoftwareGiLights& previous, const SoftwareGiLights& current)
{
	// Directions are normalized when enabled. Treat a large jump as a lighting cut.
	constexpr float kMinSunCosine = 0.9659258f; // 15 degrees per frame.
	return previous.sun_gain == current.sun_gain && previous.sun_shadows == current.sun_shadows &&
		(previous.sun_direction == current.sun_direction || previous.sun_direction.dot(current.sun_direction) >= kMinSunCosine);
}

}  // namespace


void RayTracedGi::Execution::prepareFilter()
{
	use_history = owner.history_valid_ && owner.previous_sky_ == sky && owner.geometry_history_version_ == geometry.history_version &&
		owner.decal_revision_ == (decals ? decals->revision() : 0) && canReprojectSun(owner.previous_lights_, lights);
	// Bilateral reprojection uses camera motion only. NRD can follow moving receivers through a TLAS refit.
	const bool bilateral_history = use_history && owner.previous_geometry_version_ == geometry.version;
	history_sample_limit = owner.denoiser_.bilateralHistoryLimit(settings, bilateral_history,
		owner.previous_view_ != camera.getViewMatrix(), owner.previous_lights_ != lights);
	owner.denoiser_.prepare(owner.device_, buffers.width, buffers.height, camera.getFarPlane(), previous_fence, settings,
		!owner.specular_ || receivers.specular_response);
}


bool RayTracedGi::Execution::filter(ICommandList& commands, bool raw)
{
	screen_distance = owner.used_screen_trace_
		? DiffuseScreenTrace::clampDistance(settings.indirect_diffuse.ssgi_max_trace_distance, receivers.depth_pyramid) : 0.0f;
	screen_hierarchy = owner.used_screen_trace_ && receivers.depth_pyramid;
	screen_reprojection = owner.used_screen_trace_ && settings.indirect_diffuse.reproject_hits;
	const auto resolution = owner.specular_ ? settings.indirect_specular.resolution : settings.indirect_diffuse.resolution;
	adaptive_block_size = frame_adaptive ? getAdaptiveRayBlockSize(resolution) : 1u;
	if (use_sky_cache != owner.previous_sky_cache_ || screen_distance != owner.previous_screen_distance_ ||
		screen_hierarchy != owner.previous_screen_hierarchy_ ||
		screen_reprojection != owner.previous_screen_reprojection_ || owner.used_hit_cache_ != owner.previous_hit_cache_ ||
		adaptive_block_size != owner.previous_adaptive_block_size_)
	{
		use_history = false;
		history_sample_limit = 0;
	}
	// Keep the previous bilateral surface intact if NRD fails and falls back in this frame.
	const uint32_t surface_index = buffers.surface[1] ? next : 0;
	filtered = owner.denoiser_.filterRays(commands, camera, receivers, *buffers.radiance, *buffers.surface[surface_index],
		config.rays_per_pixel, use_history, owner.previous_lights_, lights, settings.indirect_specular.anti_aliasing);
	if (raw)
	{
		// Resolve the same samples and material as Indirect Only without mixing in history.
		if (filtered) filtered = owner.denoiser_.noisyInput();
		history_sample_limit = 0;
	}
	if (filtered)
	{
		next = surface_index;
		return true;
	}
	if (!buffers.surface[1]) history_sample_limit = 0;
	return buffers.ensureBilateralHistory() && accumulateHistory(commands);
}


bool RayTracedGi::Execution::accumulateHistory(ICommandList& commands)
{
	const auto& eye = camera.getPosition();
	const FrameConstants frame{
		camera.buildInverseViewProjection(eye), camera.getViewProjectionMatrix(), owner.previous_view_projection_,
		buffers.width, buffers.height, sample_offset, history_sample_limit,
		geometry.distance, config.rays_per_pixel, eye.x, eye.y, eye.z,
		settings.indirect_specular.anti_aliasing ? 1u : 0u, use_ssr_fallback ? 1u : 0u
	};
	PROFILE_GPU(commands, "Temporal accumulation");
	commands.setPipelineState(owner.history_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth),
		DescriptorResource::textureSRV(&receivers.normal), DescriptorResource::bufferSRV(buffers.radiance),
		DescriptorResource::textureSRV(buffers.light[owner.history_index_].get()),
		DescriptorResource::textureSRV(buffers.surface[owner.history_index_].get()),
		DescriptorResource::textureUAV(*buffers.light[next]), DescriptorResource::textureUAV(*buffers.surface[next]) });
	commands.setComputeRoot32BitConstants(1, sizeof(frame) / sizeof(uint32_t), &frame);
	commands.dispatch((buffers.width + 7) / 8, (buffers.height + 7) / 8, 1);
	return !commands.hasDescriptorBindingFailure();
}


bool RayTracedGi::Execution::resolve(ICommandList& commands, ITexture& result)
{
	{
		PROFILE_GPU(commands, "Bilateral resolve");
		commands.setPipelineState(owner.resolve_);
		commands.setRenderTarget(result);
		commands.setFullscreenViewport(result);
		const std::array bindings{ DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::textureSRV(&receivers.normal),
			DescriptorResource::textureSRV(&receivers.base_color), DescriptorResource::textureSRV(&receivers.material),
			DescriptorResource::textureSRV(&receivers.emissive), DescriptorResource::textureSRV(&receivers.specular),
			DescriptorResource::textureSRV(filtered ? filtered : buffers.light[next].get()),
			DescriptorResource::textureSRV(buffers.surface[next].get()),
			DescriptorResource::textureSRV(receivers.specular_response ? receivers.specular_response : &receivers.specular) };
		commands.setDescriptorSet(0, std::span(bindings).first(owner.specular_ ? 9 : 8));
		const bool reblur = filtered && owner.denoiser_.rayMethod() == ESoftwareGiDenoiser::kReblur;
		const ResolveConstants constants{ camera.getNearPlane(), camera.getFarPlane(), reblur ? 1u : 0u };
		commands.setGraphicsRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.draw(3, 0);
	}
	return !commands.hasDescriptorBindingFailure();
}


bool RayTracedGi::Execution::composite(ICommandList& commands, ITexture& result, ITexture* composite_target)
{
	if (composite_target && !commands.hasDescriptorBindingFailure())
	{
		PROFILE_GPU(commands, "Composite");
		commands.setPipelineState(owner.composite_);
		commands.setRenderTarget(*composite_target);
		commands.setFullscreenViewport(*composite_target);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&result) });
		commands.draw(3, 0);
	}
	return !commands.hasDescriptorBindingFailure();
}


void RayTracedGi::Execution::commitHistory()
{
	owner.history_index_ = next;
	owner.history_valid_ = true;
	owner.previous_view_ = camera.getViewMatrix();
	owner.previous_view_projection_ = camera.getViewProjectionMatrix();
	owner.previous_lights_ = lights;
	owner.previous_sky_ = sky;
	owner.previous_rays_per_pixel_ = config.rays_per_pixel;
	owner.previous_bounce_count_ = config.bounce_count;
	owner.previous_shared_primary_ = primary.from_sky;
	owner.previous_sky_cache_ = use_sky_cache;
	owner.previous_adaptive_block_size_ = adaptive_block_size;
	owner.previous_merge_sky_bounces_ = config.merge_sky_bounces;
	owner.previous_brdf_bounces_ = config.brdf_bounces;
	owner.previous_sun_csm_ = settings.ray_tracing.sun_csm;
	owner.previous_ssr_fallback_ = use_ssr_fallback;
	owner.previous_ssr_hierarchical_ = use_ssr_fallback && receivers.ssr_hierarchical;
	owner.previous_screen_distance_ = screen_distance;
	owner.previous_screen_hierarchy_ = screen_hierarchy;
	owner.previous_screen_reprojection_ = screen_reprojection;
	owner.previous_hit_cache_ = owner.used_hit_cache_;
	owner.geometry_history_version_ = geometry.history_version;
	owner.decal_revision_ = decals ? decals->revision() : 0;
	owner.previous_geometry_version_ = geometry.version;
	owner.sample_offset_ += config.rays_per_pixel;
}

}  // namespace render
