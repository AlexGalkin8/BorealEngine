#include <engine/settings.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>

#include "../../../third_party/tinygltf/source/json.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>


namespace {

using Json = nlohmann::json;


// Projects use arrays of option objects. The editor updates the first matching entry.
const Json& section(const Json& document, const char* name)
{
	const auto found = document.find(name);
	return found != document.end() ? *found : document;
}


template<class T>
const T* option(const Json& entries, const char* key)
{
	if (entries.is_array())
	{
		for (const auto& entry : entries)
		{
			const auto found = entry.find(key);
			if (found != entry.end()) return found->get_ptr<const T*>();
		}
		return nullptr;
	}

	const auto found = entries.find(key);
	return found != entries.end() ? found->get_ptr<const T*>() : nullptr;
}


std::string extractStringValue(const Json& entries, const char* key)
{
	const auto* value = option<std::string>(entries, key);
	return value && value->find('\0') == std::string::npos ? *value : std::string{};
}


bool extractUIntValue(const Json& entries, const char* key, uint32_t& value)
{
	const auto* number = option<Json::number_unsigned_t>(entries, key);
	if (!number || *number > std::numeric_limits<uint32_t>::max()) return false;
	value = static_cast<uint32_t>(*number);
	return true;
}


bool extractBoolValue(const Json& entries, const char* key, bool& value)
{
	const auto* flag = option<bool>(entries, key);
	if (!flag) return false;
	value = *flag;
	return true;
}

}  // namespace


std::unique_ptr<engine::Settings> engine::loadSettingsFromFile(const std::string& settings_file_path)
{
	auto settings = std::make_unique<engine::Settings>();
	const std::filesystem::path path(std::u8string(settings_file_path.begin(), settings_file_path.end()));
	std::ifstream input(path, std::ios::binary);
	if (!input)
	{
		LOG_WARNING("Startup", "Cannot read settings file '{}'. Using defaults.", settings_file_path);
		return settings;
	}

	const auto document = Json::parse(input, nullptr, false);
	if (!document.is_object() || input.bad())
	{
		LOG_WARNING("Startup", "Invalid settings file '{}'. Using defaults.", settings_file_path);
		return settings;
	}

	const auto& window = section(document, "engine");
	const auto& renderer = section(document, "renderer");
	const std::string data_root_path = extractStringValue(window, "data_root_path");
	if (!data_root_path.empty())
	{
		settings->engine_settings.data_root_path = data_root_path;
	}

	const std::string default_scene_name = extractStringValue(window, "default_scene_name");
	if (!default_scene_name.empty())
	{
		settings->engine_settings.default_scene_name = default_scene_name;
	}

	const std::string input_config_name = extractStringValue(window, "input_config_name");
	if (!input_config_name.empty())
	{
		settings->engine_settings.input_config_name = input_config_name;
	}

	const std::string window_name_utf8 = extractStringValue(window, "window_name");
	if (!window_name_utf8.empty())
	{
		settings->engine_settings.window_name = utility::translateStringToWString(window_name_utf8);
	}

	uint32_t width = 0;
	if (extractUIntValue(window, "window_width", width) && width > 0)
	{
		settings->engine_settings.window_width = width;
	}

	uint32_t height = 0;
	if (extractUIntValue(window, "window_height", height) && height > 0)
	{
		settings->engine_settings.window_height = height;
	}

	extractBoolValue(window, "fullscreen", settings->engine_settings.fullscreen);
	uint32_t frame_rate_limit = 0;
	if (extractUIntValue(window, "frame_rate_limit", frame_rate_limit) && frame_rate_limit <= 1000)
	{
		settings->engine_settings.frame_rate_limit = frame_rate_limit;
	}

	const std::string ambient_occlusion = extractStringValue(renderer, "ambient_occlusion");
	if (ambient_occlusion == "raster")
	{
		settings->render_settings.ambient_occlusion = render::EAmbientOcclusion::kRaster;
	}
	else if (ambient_occlusion == "compute")
	{
		settings->render_settings.ambient_occlusion = render::EAmbientOcclusion::kCompute;
	}
	else if (ambient_occlusion == "xegtao")
	{
		settings->render_settings.ambient_occlusion = render::EAmbientOcclusion::kXeGtao;
	}
	if (extractStringValue(renderer, "taa_implementation") == "compute")
	{
		settings->render_settings.taa_implementation = render::ETaaImplementation::kCompute;
	}
	extractBoolValue(renderer, "gpu_sorting", settings->render_settings.passes.geometry.gpu_sorting);
	extractBoolValue(renderer, "gpu_occlusion_culling", settings->render_settings.passes.geometry.gpu_occlusion_culling);
	extractBoolValue(renderer, "screen_space_reflections", settings->render_settings.passes.indirect_specular.ssr);
	extractBoolValue(renderer, "software_specular_reflections", settings->render_settings.passes.indirect_specular.software_specular);
	extractBoolValue(renderer, "software_specular_ssr_fallback", settings->render_settings.passes.indirect_specular.ssr_fallback);
	bool instanced_bvh = false;
	const bool legacy_instanced_bvh = extractBoolValue(renderer, "ray_tracing_instanced_bvh", instanced_bvh);
	const auto bvh_mode = extractStringValue(renderer, "ray_tracing_bvh_mode");
	if (bvh_mode == "flat" || (bvh_mode.empty() && legacy_instanced_bvh && !instanced_bvh))
	{
		settings->render_settings.passes.ray_tracing.bvh_mode = render::ERayTracingBvhMode::kFlat;
	}
	else if (bvh_mode == "spatial_shared_wide" || bvh_mode == "spatial_shared_wide_sbvh" ||
		bvh_mode == "spatial_shared_blas" || bvh_mode == "spatial_alternate_roots" || bvh_mode == "spatial_clusters" ||
		bvh_mode == "mesh_instances" || (bvh_mode.empty() && instanced_bvh))
	{
		settings->render_settings.passes.ray_tracing.bvh_mode = render::ERayTracingBvhMode::kSpatialSharedWide;
	}
	else if (bvh_mode == "compressed_bvh4" || bvh_mode == "bvh4" || bvh_mode == "bvh8")
	{
		settings->render_settings.passes.ray_tracing.bvh_mode = render::ERayTracingBvhMode::kCompressedWide4;
	}
	uint32_t cluster_triangles = render::kDefaultRayTracingClusterTriangles;
	if (extractUIntValue(renderer, "ray_tracing_cluster_triangles", cluster_triangles) &&
		std::ranges::find(render::kRayTracingClusterTriangleCounts, cluster_triangles) != std::end(render::kRayTracingClusterTriangleCounts))
	{
		settings->render_settings.passes.ray_tracing.cluster_triangles = cluster_triangles;
	}
	uint32_t leaf_triangles = 1;
	if (extractUIntValue(renderer, "ray_tracing_leaf_triangles", leaf_triangles) &&
		std::ranges::find(render::kRayTracingLeafTriangleCounts, leaf_triangles) != std::end(render::kRayTracingLeafTriangleCounts))
	{
		settings->render_settings.passes.ray_tracing.leaf_triangles = leaf_triangles;
	}
	const auto ray_geometry_lod = extractStringValue(renderer, "ray_tracing_geometry_lod");
	if (ray_geometry_lod == "medium")
	{
		settings->render_settings.passes.ray_tracing.geometry_lod = render::ERayTracingGeometryLod::kMedium;
	}
	else if (ray_geometry_lod == "low")
	{
		settings->render_settings.passes.ray_tracing.geometry_lod = render::ERayTracingGeometryLod::kLow;
	}
	const auto specular_resolution = extractStringValue(renderer, "software_specular_resolution");
	if (specular_resolution == "half")
	{
		settings->render_settings.passes.indirect_specular.resolution = render::ESoftwareGiPixelResolution::kHalf;
	}
	else if (specular_resolution == "quarter")
	{
		settings->render_settings.passes.indirect_specular.resolution = render::ESoftwareGiPixelResolution::kQuarter;
	}
	else if (specular_resolution == "adaptive")
	{
		settings->render_settings.passes.indirect_specular.resolution = render::ESoftwareGiPixelResolution::kAdaptive;
	}
	else if (specular_resolution == "adaptive_4x4")
	{
		settings->render_settings.passes.indirect_specular.resolution = render::ESoftwareGiPixelResolution::kAdaptive4x4;
	}
	uint32_t steps = 0;
	if (extractUIntValue(renderer, "ssr_step_count", steps) && render::isValidSsrStepCount(steps))
	{
		settings->render_settings.passes.indirect_specular.ssr_step_count = steps;
	}
	uint32_t bounces = 0;
	if (extractUIntValue(renderer, "software_gi_bounces", bounces) &&
		bounces >= render::kSoftwareGiMinDiffuseBounces && bounces <= render::kSoftwareGiMaxDiffuseBounces)
	{
		settings->render_settings.passes.indirect_diffuse.bounces = bounces;
	}
	uint32_t rays = 0;
	if (extractUIntValue(renderer, "software_gi_rays_per_pixel", rays) &&
		rays >= render::kSoftwareGiMinRaysPerPixel && rays <= render::kSoftwareGiMaxRaysPerPixel)
	{
		settings->render_settings.passes.indirect_diffuse.rays_per_pixel = rays;
	}
	const auto diffuse_resolution = extractStringValue(renderer, "software_gi_pixel_resolution");
	if (diffuse_resolution == "adaptive")
	{
		settings->render_settings.passes.indirect_diffuse.resolution = render::ESoftwareGiPixelResolution::kAdaptive;
	}
	else if (diffuse_resolution == "adaptive_4x4")
	{
		settings->render_settings.passes.indirect_diffuse.resolution = render::ESoftwareGiPixelResolution::kAdaptive4x4;
	}
	else if (diffuse_resolution == "half")
	{
		settings->render_settings.passes.indirect_diffuse.resolution = render::ESoftwareGiPixelResolution::kHalf;
	}
	else if (diffuse_resolution == "quarter")
	{
		settings->render_settings.passes.indirect_diffuse.resolution = render::ESoftwareGiPixelResolution::kQuarter;
	}
	else if (diffuse_resolution == "1080p")
	{
		settings->render_settings.passes.indirect_diffuse.resolution = render::ESoftwareGiPixelResolution::k1080p;
	}
	extractBoolValue(renderer, "software_gi_sky_bounce_cache", settings->render_settings.passes.ray_tracing.sky_bounce_cache);
	extractBoolValue(renderer, "software_gi_ssgi_fallback", settings->render_settings.passes.indirect_diffuse.ssgi_fallback);
	extractBoolValue(renderer, "software_gi_reproject_hits", settings->render_settings.passes.indirect_diffuse.reproject_hits);
	extractBoolValue(renderer, "software_gi_hit_lighting_cache", settings->render_settings.passes.ray_tracing.hit_lighting_cache);
	if (extractStringValue(renderer, "ssgi_trace_method") == "fidelityfx_sssr")
	{
		settings->render_settings.passes.indirect_diffuse.ssgi_trace_method = render::ESsgiTraceMethod::kFidelityFxSssr;
	}
	if (extractStringValue(renderer, "ssr_trace_method") == "fidelityfx_sssr")
	{
		settings->render_settings.passes.indirect_specular.ssr_trace_method = render::ESsgiTraceMethod::kFidelityFxSssr;
	}
	extractBoolValue(renderer, "software_gi_brdf_bounces", settings->render_settings.passes.indirect_diffuse.brdf_bounces);
	extractBoolValue(renderer, "software_gi_merge_sky_bounces", settings->render_settings.passes.indirect_diffuse.merge_sky_bounces);
	extractBoolValue(renderer, "software_gi_sun_csm", settings->render_settings.passes.ray_tracing.sun_csm);
	extractBoolValue(renderer, "pair_gi_specular_primary_rays", settings->render_settings.passes.ray_tracing.pair_gi_specular_primary_rays);
	extractBoolValue(renderer, "pair_gi_specular_shadows", settings->render_settings.passes.ray_tracing.pair_gi_specular_shadows);
	const auto ray_compaction = extractStringValue(renderer, "ray_compaction");
	if (ray_compaction == "off" || ray_compaction == "disabled")
	{
		settings->render_settings.passes.ray_tracing.compaction = render::ERayCompactionMode::kDisabled;
	}
	else if (ray_compaction == "any_hit")
	{
		settings->render_settings.passes.ray_tracing.compaction = render::ERayCompactionMode::kAnyHit;
	}
	else if (ray_compaction == "any_hit_and_bounces")
	{
		settings->render_settings.passes.ray_tracing.compaction = render::ERayCompactionMode::kAnyHitAndBounces;
	}
	const auto ray_sorting = extractStringValue(renderer, "ray_sorting");
	if (ray_sorting == "origin_direction")
	{
		settings->render_settings.passes.ray_tracing.sorting = render::ERaySortingMode::kOriginDirection;
	}

	uint32_t render_width = 0;
	if (extractUIntValue(renderer, "render_width", render_width) && render_width > 0)
	{
		settings->render_settings.render_width = render_width;
	}

	uint32_t render_height = 0;
	if (extractUIntValue(renderer, "render_height", render_height) && render_height > 0)
	{
		settings->render_settings.render_height = render_height;
	}

	if (settings->render_settings.render_width == 0)
	{
		settings->render_settings.render_width = settings->engine_settings.window_width;
	}

	if (settings->render_settings.render_height == 0)
	{
		settings->render_settings.render_height = settings->engine_settings.window_height;
	}

	return settings;
}
