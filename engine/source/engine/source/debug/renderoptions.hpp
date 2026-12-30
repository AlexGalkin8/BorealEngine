#pragma once

#include "../renderquality.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <map>
#include <string>
#include <type_traits>


namespace engine {

using RenderOptions = std::map<std::string, std::string, std::less<>>;

// Only remember edits made while drawing the menu. Scene data, including EV,
// and application-selected defaults are not part of the window layout.
template<class Settings, class Visit>
void visitRenderOptions(Settings& current, const render::RenderSettings& previous, Visit visit)
{
	visit("LightingModel", current.lighting_model, previous.lighting_model, 0, 2);
	const auto profile = [&](const char* prefix, auto& value, const render::NrdTuning& old, bool reblur, bool rays)
	{
		// Only the read-only save path can skip unchanged profiles. Restore starts with equal values.
		if constexpr (std::is_const_v<Settings>)
			if (value == old) return;
		const auto field = [&](const char* name, auto& target, auto before, double low = 0, double high = 1)
		{
			visit(std::format("denoising.{}.{}", prefix, name).c_str(), target, before, low, high);
		};
		field("history", value.history, old.history, 0, reblur ? 63 : 255);
		field("fast", value.fast_history, old.fast_history, 0, value.history);
		field("fix", value.history_fix, old.history_fix, 0, 3);
		field("sigma", value.clamp_sigma, old.clamp_sigma, 1, 3);
		field("prepass", value.prepass_radius, old.prepass_radius, 0, 100);
		field("anti_firefly", value.anti_firefly, old.anti_firefly);
		if (reblur)
		{
			field("stabilization", value.stabilization, old.stabilization, 0, 63);
			field("firefly_scale", value.firefly_scale, old.firefly_scale, 1, 3);
			field("max_radius", value.max_radius, old.max_radius, 0, 100);
			field("min_radius", value.min_radius, old.min_radius, 0, value.max_radius);
			field("plane_distance", value.plane_distance, old.plane_distance, .001, .1);
			field("min_hit_distance_weight", value.min_hit_distance_weight, old.min_hit_distance_weight, .001, .2);
			field("lobe_angle_fraction", value.lobe_angle_fraction, old.lobe_angle_fraction, .01, 1);
			field("antilag", value.antilag_sigma, old.antilag_sigma, .1, 10);
		}
		else
		{
			field("iterations", value.iterations, old.iterations, 2, 8);
			field("luminance", value.luminance, old.luminance, .1, 10);
			field("depth", value.depth_threshold, old.depth_threshold, .0001, .05);
			field("normal", value.normal_power, old.normal_power, .1, 64);
		}
		if (rays)
		{
			field("responsive", value.responsive, old.responsive);
			field("moving", value.moving_history, old.moving_history, 0, 63);
			field("moving_fast", value.moving_fast, old.moving_fast, 0, 63);
		}
	};
	auto& filters = current.passes.denoising;
	const auto& previous_filters = previous.passes.denoising;
	profile("gi_reblur", filters.gi_reblur, previous_filters.gi_reblur, true, true);
	profile("gi_relax", filters.gi_relax, previous_filters.gi_relax, false, true);
	profile("specular", filters.specular, previous_filters.specular, true, true);
	profile("sky", filters.sky, previous_filters.sky, false, false);
	profile("ao", filters.ao, previous_filters.ao, false, false);
	visit("denoising.bilateral", filters.bilateral_samples, previous_filters.bilateral_samples, 0, 256);
	visit("denoising.bilateral_moving", filters.bilateral_moving_samples, previous_filters.bilateral_moving_samples, 0, 256);
	visit("AmbientOcclusion", current.ambient_occlusion, previous.ambient_occlusion, 0, 2);
	visit("TaaImplementation", current.taa_implementation, previous.taa_implementation, 0, 1);

	{
		auto& value = current.passes.geometry;
		const auto& old = previous.passes.geometry;
		visit("geometry.lod_error_pixels", value.lod_error_pixels, old.lod_error_pixels, 1, 4);
		visit("geometry.gpu_mesh_culling", value.gpu_mesh_culling, old.gpu_mesh_culling);
		visit("geometry.gpu_occlusion_culling", value.gpu_occlusion_culling, old.gpu_occlusion_culling);
		visit("geometry.gpu_sorting", value.gpu_sorting, old.gpu_sorting);
		visit("geometry.depth_prepass", value.depth_prepass, old.depth_prepass);
		visit("geometry.gbuffer", value.gbuffer, old.gbuffer);
		visit("geometry.sky", value.sky, old.sky);
		visit("geometry.forward_translucency", value.forward_translucency, old.forward_translucency);
	}

	{
		auto& value = current.passes.direct;
		const auto& old = previous.passes.direct;
		visit("direct.enabled", value.enabled, old.enabled);
		visit("direct.tiled_point_lights", value.tiled_point_lights, old.tiled_point_lights);
	}

	{
		auto& value = current.passes.shadows;
		const auto& old = previous.passes.shadows;
		visit("shadows.directional_filter_limit", value.directional_filter_limit, old.directional_filter_limit, 0, 2);
		visit("shadows.directional", value.directional, old.directional);
		visit("shadows.point", value.point, old.point);
		visit("shadows.point_strength_percent", value.point_strength_percent, old.point_strength_percent, 0, 100);
		visit("shadows.point_filtering", value.point_filtering, old.point_filtering);
		visit("shadows.point_pcss", value.point_pcss, old.point_pcss);
	}

	{
		auto& value = current.passes.ambient_occlusion;
		const auto& old = previous.passes.ambient_occlusion;
		visit("ambient_occlusion.enabled", value.enabled, old.enabled);
		visit("ambient_occlusion.blur", value.blur, old.blur);
		visit("ambient_occlusion.ssao_radius", value.ssao_radius, old.ssao_radius, .05, 1);
		visit("ambient_occlusion.ssao_power", value.ssao_power, old.ssao_power, .5, 5);
		visit("ambient_occlusion.ssao_sample_count", value.ssao_sample_count, old.ssao_sample_count, 8, 32);
		visit("ambient_occlusion.xegtao_radius", value.xegtao_radius, old.xegtao_radius, .05, 2);
		visit("ambient_occlusion.xegtao_quality", value.xegtao_quality, old.xegtao_quality, 0, 3);
		visit("ambient_occlusion.xegtao_denoise", value.xegtao_denoise, old.xegtao_denoise, 0, 4);
		visit("ambient_occlusion.ssao_noise_pattern", value.ssao_noise_pattern, old.ssao_noise_pattern, 0, 1);
		visit("ambient_occlusion.xegtao_tuning.radius_multiplier", value.xegtao_tuning.radius_multiplier, old.xegtao_tuning.radius_multiplier, .3, 3);
		visit("ambient_occlusion.xegtao_tuning.falloff_range", value.xegtao_tuning.falloff_range, old.xegtao_tuning.falloff_range, .01, 1);
		visit("ambient_occlusion.xegtao_tuning.sample_distribution_power", value.xegtao_tuning.sample_distribution_power, old.xegtao_tuning.sample_distribution_power, 1, 3);
		visit("ambient_occlusion.xegtao_tuning.thin_occluder_compensation", value.xegtao_tuning.thin_occluder_compensation, old.xegtao_tuning.thin_occluder_compensation, 0, .7);
		visit("ambient_occlusion.xegtao_tuning.final_power", value.xegtao_tuning.final_power, old.xegtao_tuning.final_power, .5, 5);
		visit("ambient_occlusion.xegtao_tuning.depth_mip_sampling_offset", value.xegtao_tuning.depth_mip_sampling_offset, old.xegtao_tuning.depth_mip_sampling_offset, 2, 6);
	}

	{
		auto& value = current.passes.indirect_diffuse;
		const auto& old = previous.passes.indirect_diffuse;
		visit("indirect_diffuse.enabled", value.enabled, old.enabled);
		visit("indirect_diffuse.ssgi", value.ssgi, old.ssgi);
		visit("indirect_diffuse.software_gi", value.software_gi, old.software_gi);
		visit("indirect_diffuse.ssgi_fallback", value.ssgi_fallback, old.ssgi_fallback);
		visit("indirect_diffuse.reproject_hits", value.reproject_hits, old.reproject_hits);
		visit("indirect_diffuse.sky_bounce", value.sky_bounce, old.sky_bounce);
		visit("indirect_diffuse.merge_sky_bounces", value.merge_sky_bounces, old.merge_sky_bounces);
		visit("indirect_diffuse.rays_per_pixel", value.rays_per_pixel, old.rays_per_pixel, render::kSoftwareGiMinRaysPerPixel, render::kSoftwareGiMaxRaysPerPixel);
		visit("indirect_diffuse.brdf_bounces", value.brdf_bounces, old.brdf_bounces);
		visit("indirect_diffuse.bounces", value.bounces, old.bounces, render::kSoftwareGiMinDiffuseBounces, render::kSoftwareGiMaxDiffuseBounces);
		visit("indirect_diffuse.resolution", value.resolution, old.resolution, 0, 16);
		visit("indirect_diffuse.denoiser", value.denoiser, old.denoiser, 0, 2);
		visit("indirect_diffuse.sky_visibility", value.sky_visibility, old.sky_visibility);
		visit("indirect_diffuse.sky_nrd_relax", value.sky_nrd_relax, old.sky_nrd_relax);
		visit("indirect_diffuse.sky_trace_distance", value.sky_trace_distance, old.sky_trace_distance,
			render::kMinSkyTraceDistance, render::kMaxSkyTraceDistance);
		visit("indirect_diffuse.ssgi_noise_pattern", value.ssgi_noise_pattern, old.ssgi_noise_pattern, 0, 1);
		visit("indirect_diffuse.ssgi_trace_method", value.ssgi_trace_method, old.ssgi_trace_method, 0, 1);
		visit("indirect_diffuse.ssgi_temporal", value.ssgi_temporal, old.ssgi_temporal);
		visit("indirect_diffuse.ssgi_ray_count", value.ssgi_ray_count, old.ssgi_ray_count, render::kMinSsgiRayCount, render::kMaxSsgiRayCount);
		visit("indirect_diffuse.ssgi_max_trace_distance", value.ssgi_max_trace_distance, old.ssgi_max_trace_distance, render::kMinSsgiTraceDistance, render::kMaxSsgiHierarchicalTraceDistance);
	}

	{
		auto& value = current.passes.indirect_specular;
		const auto& old = previous.passes.indirect_specular;
		visit("indirect_specular.ssr", value.ssr, old.ssr);
		visit("indirect_specular.software_specular", value.software_specular, old.software_specular);
		visit("indirect_specular.ssr_fallback", value.ssr_fallback, old.ssr_fallback);
		// Fixed 1080p (0) is a diffuse-only choice. Ignore invalid overrides so the project or preset wins.
		visit("indirect_specular.resolution", value.resolution, old.resolution, 1, 16);
		visit("indirect_specular.anti_aliasing", value.anti_aliasing, old.anti_aliasing);
		visit("indirect_specular.ssr_noise_pattern", value.ssr_noise_pattern, old.ssr_noise_pattern, 0, 1);
		visit("indirect_specular.ssr_trace_method", value.ssr_trace_method, old.ssr_trace_method, 0, 1);
		visit("indirect_specular.ssr_step_count", value.ssr_step_count, old.ssr_step_count, render::kAutoSsrStepCount, render::kMaxSsrStepCount);
		visit("indirect_specular.ssr_max_trace_distance", value.ssr_max_trace_distance, old.ssr_max_trace_distance, render::kMinSsrTraceDistance, render::kMaxSsrTraceDistance);
	}

	{
		auto& value = current.passes.ray_tracing;
		const auto& old = previous.passes.ray_tracing;
		visit("ray_tracing.hit_lighting_cache", value.hit_lighting_cache, old.hit_lighting_cache);
		visit("ray_tracing.sun_csm", value.sun_csm, old.sun_csm);
		visit("ray_tracing.sky_bounce_cache", value.sky_bounce_cache, old.sky_bounce_cache);
		visit("ray_tracing.compaction", value.compaction, old.compaction, 0, 2);
		visit("ray_tracing.sorting", value.sorting, old.sorting, 0, 1);
		visit("ray_tracing.pair_gi_specular_primary_rays", value.pair_gi_specular_primary_rays, old.pair_gi_specular_primary_rays);
		visit("ray_tracing.pair_gi_specular_shadows", value.pair_gi_specular_shadows, old.pair_gi_specular_shadows);
		visit("ray_tracing.geometry_lod", value.geometry_lod, old.geometry_lod, 0, 2);
		visit("ray_tracing.bvh_mode", value.bvh_mode, old.bvh_mode, 0, 2);
		visit("ray_tracing.cluster_triangles", value.cluster_triangles, old.cluster_triangles, 65536, 1048576);
		visit("ray_tracing.leaf_triangles", value.leaf_triangles, old.leaf_triangles, 1, 8);
	}

	{
		auto& value = current.passes.postprocess;
		const auto& old = previous.passes.postprocess;
		visit("postprocess.enabled", value.enabled, old.enabled);
		visit("postprocess.anti_aliasing.taa", value.anti_aliasing.taa, old.anti_aliasing.taa);
		visit("postprocess.anti_aliasing.taa_jitter", value.anti_aliasing.taa_jitter, old.anti_aliasing.taa_jitter);
		visit("postprocess.anti_aliasing.taa_debug_view", value.anti_aliasing.taa_debug_view, old.anti_aliasing.taa_debug_view, 0, 2);
		visit("postprocess.anti_aliasing.fxaa", value.anti_aliasing.fxaa, old.anti_aliasing.fxaa);
		visit("postprocess.anti_aliasing.fxaa_search_steps", value.anti_aliasing.fxaa_search_steps, old.anti_aliasing.fxaa_search_steps, 1, 8);
		visit("postprocess.exposure.enabled", value.exposure.enabled, old.exposure.enabled);
		visit("postprocess.exposure.automatic", value.exposure.automatic, old.exposure.automatic);
		visit("postprocess.exposure.brighten_rate", value.exposure.brighten_rate, old.exposure.brighten_rate, .1, 10);
		visit("postprocess.exposure.darken_rate", value.exposure.darken_rate, old.exposure.darken_rate, .1, 10);
		visit("postprocess.tone_mapping.enabled", value.tone_mapping.enabled, old.tone_mapping.enabled);
	}
}


inline bool rememberRenderOptions(RenderOptions& options, const render::RenderSettings& current, const render::RenderSettings& previous)
{
	bool changed = false;
	visitRenderOptions(current, previous, [&](const char* key, auto value, auto old, double = 0, double = 1)
	{
		if (value == old) return;
		if constexpr (std::is_floating_point_v<decltype(value)>) options[key] = std::format("{}", value);
		else options[key] = std::to_string(static_cast<int>(value));
		changed = true;
	});
	return changed;
}


inline render::RenderSettings restoreRenderOptions(const render::RenderSettings& initial, const RenderOptions& options,
	const RenderQualityPreferences& preferences)
{
	auto settings = initial;
	const auto restore = [&](const char* key, auto& target, auto, double low = 0, double high = 1)
	{
		const auto found = options.find(key);
		if (found == options.end()) return;
		using T = std::remove_reference_t<decltype(target)>;
		std::conditional_t<std::is_floating_point_v<T>, float, int> value{};
		const auto& text = found->second;
		const auto end = text.data() + text.size();
		const auto parsed = std::from_chars(text.data(), end, value);
		if (parsed.ec != std::errc{} || parsed.ptr != end || !(value >= static_cast<decltype(value)>(low) &&
			value <= static_cast<decltype(value)>(high))) return;
		if constexpr (std::is_same_v<T, render::ESoftwareGiPixelResolution>)
			if (value && (value & (value - 1))) return;
		target = static_cast<T>(value);
	};

	// Resolve the saved methods before applying budgets. Replay manual values last so Advanced wins.
	const auto apply = [&]()
	{
		auto& steps = settings.passes.indirect_specular.ssr_step_count;
		const auto previous_steps = steps;
		visitRenderOptions(settings, initial, restore);
		if (!render::isValidSsrStepCount(steps)) steps = previous_steps;
	};
	if (!options.empty()) apply();
	preferences.restore(settings.passes, settings.ambient_occlusion);
	if (options.empty()) return settings;
	if (std::ranges::any_of(preferences.entries, [](const auto& entry) { return entry.quality != ERenderQuality::kCustom; })) apply();

	auto& diffuse = settings.passes.indirect_diffuse;
	diffuse.ssgi_max_trace_distance = std::min(diffuse.ssgi_max_trace_distance, render::getSsgiMaxTraceDistance(diffuse.ssgi_trace_method));
	auto& rays = settings.passes.ray_tracing;
	if (std::ranges::find(render::kRayTracingClusterTriangleCounts, rays.cluster_triangles) == std::end(render::kRayTracingClusterTriangleCounts))
		rays.cluster_triangles = initial.passes.ray_tracing.cluster_triangles;
	if (std::ranges::find(render::kRayTracingLeafTriangleCounts, rays.leaf_triangles) == std::end(render::kRayTracingLeafTriangleCounts))
		rays.leaf_triangles = initial.passes.ray_tracing.leaf_triangles;
	return settings;
}

}  // namespace engine
