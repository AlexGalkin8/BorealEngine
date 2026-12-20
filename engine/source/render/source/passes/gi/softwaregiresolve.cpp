#include "softwaregitraceinternal.hpp"

#include "diffusescreentrace.hpp"
#include "nrddenoiser.hpp"
#include "interface/renderdevice.h"

#include <engine/render/debug/gpuprofiler.h>
#include <engine/core/utility/log.h>
#include <engine/scene/camera.h>


namespace render {

using namespace pixelgi;

namespace {

bool sameSunLighting(const SoftwareGiLights& previous, const SoftwareGiLights& current)
{
	return previous.sun_direction == current.sun_direction && previous.sun_gain == current.sun_gain &&
		previous.sun_shadows == current.sun_shadows && previous.sun_trace_distance == current.sun_trace_distance;
}

}  // namespace


void SoftwareGiPixelTrace::Execution::prepareFilter()
{
	use_history = owner.history_valid_ && owner.previous_sky_ == sky && owner.geometry_version_ == geometry.version &&
		sameSunLighting(owner.previous_lights_, lights);
	// The bilateral fallback has only receiver motion and cannot reproject mirror reflections.
	const bool use_bilateral_history = use_history && owner.previous_denoiser_ == ESoftwareGiDenoiser::kTemporalBilateral &&
		(!owner.specular_ || owner.previous_view_ == camera.getViewMatrix());
	// Unlike NRD, the fallback has no local anti-lag. Shorten its history on point light changes.
	// A point light can disappear from the active set entirely. Keep history outside its influence
	// and let the denoiser adapt to the changed radiance instead of restarting both full-screen signals.
	point_light_changed = use_history && owner.previous_lights_ != lights;
	history_sample_limit = use_bilateral_history ? (point_light_changed ? 8u : 64u) : 0u;
	if (nrd_requested && !selected.creation_attempted)
	{
		selected.creation_attempted = true;
		selected.nrd = owner.specular_ ? NrdDenoiser::createForSoftwareSpecular(owner.device_) : NrdDenoiser::createForPixelGi(owner.device_, denoiser);
	}
	try_nrd = nrd_requested && (!owner.specular_ || receivers.specular_response) && selected.nrd &&
		selected.nrd->resize(buffers.width, buffers.height, previous_fence);
}


bool SoftwareGiPixelTrace::Execution::filter(ICommandList& commands)
{
	screen_distance = owner.used_screen_trace_
		? DiffuseScreenTrace::clampDistance(settings.ssgi_max_trace_distance, receivers.depth_pyramid) : 0.0f;
	screen_hierarchy = owner.used_screen_trace_ && receivers.depth_pyramid;
	screen_reprojection = owner.used_screen_trace_ && settings.software_gi_reproject_hits;
	const auto resolution = owner.specular_ ? settings.software_specular_resolution : settings.software_gi_pixel_resolution;
	adaptive_block_size = frame_adaptive ? getAdaptiveRayBlockSize(resolution) : 1u;
	if (screen_distance != owner.previous_screen_distance_ || screen_hierarchy != owner.previous_screen_hierarchy_ ||
		screen_reprojection != owner.previous_screen_reprojection_ || owner.used_hit_cache_ != owner.previous_hit_cache_ ||
		adaptive_block_size != owner.previous_adaptive_block_size_)
	{
		use_history = false;
		history_sample_limit = 0;
	}
	using History = NrdDenoiser::History;
	const auto history = !use_history || owner.previous_denoiser_ != denoiser ? History::kReset :
		(point_light_changed ? History::kResponsive : History::kContinue);
	filtered = try_nrd
		? selected.nrd->execute(commands, camera, receivers, *buffers.radiance, *buffers.surface[next], config.rays_per_pixel,
			history, owner.previous_lights_, lights, settings.specular_anti_aliasing)
		: nullptr;
	if (nrd_requested && !filtered && !selected.fallback_reported)
	{
		LOG_WARNING(owner.specular_ ? "Software Specular" : "Software GI", "NRD {} is unavailable, using temporal accumulation and bilateral filtering",
			denoiser == Method::kReblur ? "REBLUR" : "RELAX");
		selected.fallback_reported = true;
	}
	return filtered || accumulateHistory(commands);
}


bool SoftwareGiPixelTrace::Execution::accumulateHistory(ICommandList& commands)
{
	const FrameConstants frame{
		camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(), owner.previous_view_projection_,
		buffers.width, buffers.height, sample_offset, history_sample_limit,
		geometry.distance, config.rays_per_pixel, camera.getPosition(), settings.specular_anti_aliasing ? 1u : 0u, use_ssr_fallback ? 1u : 0u
	};
	PROFILE_GPU(commands, "Temporal accumulation");
	commands.transitionTexture(receivers.depth, State::kDepthWrite, State::kShaderResource);
	transition(commands, { buffers.radiance }, State::kCommon, State::kShaderResource);
	commands.transitionTexture(*buffers.light[next], State::kShaderResource, State::kUnorderedAccess);
	commands.transitionTexture(*buffers.surface[next], State::kShaderResource, State::kUnorderedAccess);
	commands.setPipelineState(owner.history_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth),
		DescriptorResource::textureSRV(&receivers.normal), DescriptorResource::bufferSRV(buffers.radiance),
		DescriptorResource::textureSRV(buffers.light[owner.history_index_]), DescriptorResource::textureSRV(buffers.surface[owner.history_index_]),
		DescriptorResource::textureUAV(*buffers.light[next]), DescriptorResource::textureUAV(*buffers.surface[next]) });
	commands.setComputeRoot32BitConstants(1, sizeof(frame) / sizeof(uint32_t), &frame);
	commands.dispatch((buffers.width + 7) / 8, (buffers.height + 7) / 8, 1);
	transition(commands, { buffers.radiance }, State::kShaderResource, State::kCommon);
	commands.transitionTexture(*buffers.light[next], State::kUnorderedAccess, State::kShaderResource);
	commands.transitionTexture(*buffers.surface[next], State::kUnorderedAccess, State::kShaderResource);
	commands.transitionTexture(receivers.depth, State::kShaderResource, State::kDepthWrite);
	return !commands.hasDescriptorBindingFailure();
}


bool SoftwareGiPixelTrace::Execution::resolve(ICommandList& commands, ITexture& result, ITexture* composite_target)
{
	{
		PROFILE_GPU(commands, "Bilateral resolve");
		commands.transitionTexture(receivers.depth, State::kDepthWrite, State::kShaderResource);
		commands.transitionTexture(result, State::kShaderResource, State::kRenderTarget);
		commands.setPipelineState(owner.resolve_);
		commands.setRenderTarget(result);
		commands.setFullscreenViewport(result);
		const std::array bindings{ DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::textureSRV(&receivers.normal),
			DescriptorResource::textureSRV(&receivers.base_color), DescriptorResource::textureSRV(&receivers.material),
			DescriptorResource::textureSRV(&receivers.emissive), DescriptorResource::textureSRV(&receivers.specular),
			DescriptorResource::textureSRV(filtered ? filtered : buffers.light[next]), DescriptorResource::textureSRV(buffers.surface[next]),
			DescriptorResource::textureSRV(receivers.specular_response ? receivers.specular_response : &receivers.specular) };
		commands.setDescriptorSet(0, std::span(bindings).first(owner.specular_ ? 9 : 8));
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
		commands.setPipelineState(owner.composite_);
		commands.setRenderTarget(*composite_target);
		commands.setFullscreenViewport(*composite_target);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&result) });
		commands.draw(3, 0);
		commands.transitionTexture(*composite_target, State::kRenderTarget, State::kShaderResource);
	}
	return !commands.hasDescriptorBindingFailure();
}


void SoftwareGiPixelTrace::Execution::commitHistory()
{
	owner.history_index_ = next;
	owner.history_valid_ = true;
	owner.previous_denoiser_ = filtered ? denoiser : Method::kTemporalBilateral;
	owner.previous_view_ = camera.getViewMatrix();
	owner.previous_view_projection_ = camera.getViewProjectionMatrix();
	owner.previous_lights_ = lights;
	owner.previous_sky_ = sky;
	owner.previous_rays_per_pixel_ = config.rays_per_pixel;
	owner.previous_bounce_count_ = config.bounce_count;
	owner.previous_shared_primary_ = primary.from_sky;
	owner.previous_sky_cache_ = config.use_sky_cache;
	owner.previous_adaptive_block_size_ = adaptive_block_size;
	owner.previous_merge_sky_bounces_ = config.merge_sky_bounces;
	owner.previous_sun_csm_ = settings.software_gi_sun_csm;
	owner.previous_ssr_fallback_ = use_ssr_fallback;
	owner.previous_ssr_hierarchical_ = use_ssr_fallback && receivers.ssr_hierarchical;
	owner.previous_screen_distance_ = screen_distance;
	owner.previous_screen_hierarchy_ = screen_hierarchy;
	owner.previous_screen_reprojection_ = screen_reprojection;
	owner.previous_hit_cache_ = owner.used_hit_cache_;
	owner.geometry_version_ = geometry.version;
	owner.sample_offset_ += config.rays_per_pixel;
}

}  // namespace render
