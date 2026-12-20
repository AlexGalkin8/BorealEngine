#include <engine/settings.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>

namespace {

static std::string readTextFile(const std::string& path)
{
	const std::filesystem::path file_path(std::u8string(path.begin(), path.end()));
	std::ifstream file(file_path, std::ios::in | std::ios::binary);
	if (!file)
	{
		return {};
	}

	std::ostringstream stream;
	stream << file.rdbuf();
	return stream.str();
}


static std::string extractStringValue(std::string_view text, std::string_view key)
{
	const std::string pattern = std::string("\"") + std::string(key) + "\"";
	const size_t key_pos = text.find(pattern);
	if (key_pos == std::string_view::npos)
	{
		return {};
	}

	const size_t colon_pos = text.find(':', key_pos + pattern.size());
	if (colon_pos == std::string_view::npos)
	{
		return {};
	}

	const size_t first_quote = text.find('"', colon_pos + 1);
	if (first_quote == std::string_view::npos)
	{
		return {};
	}

	const size_t second_quote = text.find('"', first_quote + 1);
	if (second_quote == std::string_view::npos)
	{
		return {};
	}

	return std::string(text.substr(first_quote + 1, second_quote - first_quote - 1));
}


static bool extractUIntValue(std::string_view text, std::string_view key, uint32_t& value)
{
	const std::string pattern = std::string("\"") + std::string(key) + "\"";
	const size_t key_pos = text.find(pattern);
	if (key_pos == std::string_view::npos)
	{
		return false;
	}

	const size_t colon_pos = text.find(':', key_pos + pattern.size());
	if (colon_pos == std::string_view::npos)
	{
		return false;
	}

	size_t number_begin = colon_pos + 1;
	while (number_begin < text.size() &&
		(text[number_begin] == ' ' || text[number_begin] == '\t' || text[number_begin] == '\n' || text[number_begin] == '\r'))
	{
		++number_begin;
	}

	size_t number_end = number_begin;
	while (number_end < text.size() && text[number_end] >= '0' && text[number_end] <= '9')
	{
		++number_end;
	}

	if (number_end <= number_begin)
	{
		return false;
	}

	try
	{
		value = static_cast<uint32_t>(std::stoul(std::string(text.substr(number_begin, number_end - number_begin))));
	}
	catch (...)
	{
		return false;
	}

	return true;
}

static bool extractBoolValue(std::string_view text, std::string_view key, bool& value)
{
	const std::string pattern = std::string("\"") + std::string(key) + "\"";
	const size_t key_pos = text.find(pattern);
	const size_t colon_pos = key_pos == std::string_view::npos ? key_pos : text.find(':', key_pos + pattern.size());
	const size_t begin = colon_pos == std::string_view::npos ? colon_pos : text.find_first_not_of(" \t\r\n", colon_pos + 1);
	if (begin == std::string_view::npos)
	{
		return false;
	}
	const std::string_view token = text.substr(begin, text.find_first_of(" \t\r\n,}]", begin) - begin);
	if (token == "true" || token == "false")
	{
		value = token == "true";
		return true;
	}
	return false;
}

} // namespace


std::unique_ptr<engine::Settings> engine::loadSettingsFromFile(const std::string& settings_file_path)
{
	auto settings = std::make_unique<engine::Settings>();

	const std::string text = readTextFile(settings_file_path);
	if (text.empty())
	{
		return settings;
	}

	const std::string data_root_path = extractStringValue(text, "data_root_path");
	if (!data_root_path.empty())
	{
		settings->engine_settings.data_root_path = data_root_path;
	}

	const std::string default_scene_name = extractStringValue(text, "default_scene_name");
	if (!default_scene_name.empty())
	{
		settings->engine_settings.default_scene_name = default_scene_name;
	}

	const std::string input_config_name = extractStringValue(text, "input_config_name");
	if (!input_config_name.empty())
	{
		settings->engine_settings.input_config_name = input_config_name;
	}

	const std::string window_name_utf8 = extractStringValue(text, "window_name");
	if (!window_name_utf8.empty())
	{
		settings->engine_settings.window_name = std::wstring(window_name_utf8.begin(), window_name_utf8.end());
	}

	uint32_t width = 0;
	if (extractUIntValue(text, "window_width", width) && width > 0)
	{
		settings->engine_settings.window_width = width;
	}

	uint32_t height = 0;
	if (extractUIntValue(text, "window_height", height) && height > 0)
	{
		settings->engine_settings.window_height = height;
	}

	const std::string ambient_occlusion = extractStringValue(text, "ambient_occlusion");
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
	if (extractStringValue(text, "taa_implementation") == "compute")
	{
		settings->render_settings.taa_implementation = render::ETaaImplementation::kCompute;
	}
	extractBoolValue(text, "gpu_sorting", settings->render_settings.passes.gpu_sorting);
	extractBoolValue(text, "gpu_occlusion_culling", settings->render_settings.passes.gpu_occlusion_culling);
	extractBoolValue(text, "screen_space_reflections", settings->render_settings.passes.screen_space_reflections);
	extractBoolValue(text, "software_specular_reflections", settings->render_settings.passes.software_specular_reflections);
	extractBoolValue(text, "software_specular_ssr_fallback", settings->render_settings.passes.software_specular_ssr_fallback);
	bool instanced_bvh = false;
	const bool legacy_instanced_bvh = extractBoolValue(text, "ray_tracing_instanced_bvh", instanced_bvh);
	const auto bvh_mode = extractStringValue(text, "ray_tracing_bvh_mode");
	if (bvh_mode == "flat" || (bvh_mode.empty() && legacy_instanced_bvh && !instanced_bvh))
	{
		settings->render_settings.passes.ray_tracing_bvh_mode = render::ERayTracingBvhMode::kFlat;
	}
	else if (bvh_mode == "spatial_shared_wide" || bvh_mode == "spatial_shared_wide_sbvh")
	{
		settings->render_settings.passes.ray_tracing_bvh_mode = render::ERayTracingBvhMode::kSpatialSharedWide;
	}
	else if (bvh_mode == "spatial_shared_blas" || bvh_mode == "spatial_alternate_roots" || bvh_mode == "spatial_clusters" ||
		bvh_mode == "mesh_instances" || (bvh_mode.empty() && instanced_bvh))
	{
		settings->render_settings.passes.ray_tracing_bvh_mode = render::ERayTracingBvhMode::kSpatialSharedBlas;
	}
	else if (bvh_mode == "compressed_bvh4" || bvh_mode == "bvh4" || bvh_mode == "bvh8")
	{
		settings->render_settings.passes.ray_tracing_bvh_mode = render::ERayTracingBvhMode::kCompressedWide4;
	}
	uint32_t cluster_triangles = render::kDefaultRayTracingClusterTriangles;
	if (extractUIntValue(text, "ray_tracing_cluster_triangles", cluster_triangles) &&
		std::ranges::find(render::kRayTracingClusterTriangleCounts, cluster_triangles) != std::end(render::kRayTracingClusterTriangleCounts))
	{
		settings->render_settings.passes.ray_tracing_cluster_triangles = cluster_triangles;
	}
	uint32_t leaf_triangles = 1;
	if (extractUIntValue(text, "ray_tracing_leaf_triangles", leaf_triangles) &&
		std::ranges::find(render::kRayTracingLeafTriangleCounts, leaf_triangles) != std::end(render::kRayTracingLeafTriangleCounts))
	{
		settings->render_settings.passes.ray_tracing_leaf_triangles = leaf_triangles;
	}
	extractBoolValue(text, "ray_tracing_prune_pending", settings->render_settings.passes.ray_tracing_prune_pending);
	const auto ray_geometry_lod = extractStringValue(text, "ray_tracing_geometry_lod");
	if (ray_geometry_lod == "medium")
	{
		settings->render_settings.passes.ray_tracing_geometry_lod = render::ERayTracingGeometryLod::kMedium;
	}
	else if (ray_geometry_lod == "low")
	{
		settings->render_settings.passes.ray_tracing_geometry_lod = render::ERayTracingGeometryLod::kLow;
	}
	const auto specular_resolution = extractStringValue(text, "software_specular_resolution");
	if (specular_resolution == "half")
	{
		settings->render_settings.passes.software_specular_resolution = render::ESoftwareGiPixelResolution::kHalf;
	}
	else if (specular_resolution == "quarter")
	{
		settings->render_settings.passes.software_specular_resolution = render::ESoftwareGiPixelResolution::kQuarter;
	}
	else if (specular_resolution == "adaptive")
	{
		settings->render_settings.passes.software_specular_resolution = render::ESoftwareGiPixelResolution::kAdaptive;
	}
	else if (specular_resolution == "adaptive_4x4")
	{
		settings->render_settings.passes.software_specular_resolution = render::ESoftwareGiPixelResolution::kAdaptive4x4;
	}
	const auto diffuse_resolution = extractStringValue(text, "software_gi_pixel_resolution");
	if (diffuse_resolution == "adaptive")
	{
		settings->render_settings.passes.software_gi_pixel_resolution = render::ESoftwareGiPixelResolution::kAdaptive;
	}
	else if (diffuse_resolution == "adaptive_4x4")
	{
		settings->render_settings.passes.software_gi_pixel_resolution = render::ESoftwareGiPixelResolution::kAdaptive4x4;
	}
	else if (diffuse_resolution == "half")
	{
		settings->render_settings.passes.software_gi_pixel_resolution = render::ESoftwareGiPixelResolution::kHalf;
	}
	else if (diffuse_resolution == "quarter")
	{
		settings->render_settings.passes.software_gi_pixel_resolution = render::ESoftwareGiPixelResolution::kQuarter;
	}
	else if (diffuse_resolution == "1080p")
	{
		settings->render_settings.passes.software_gi_pixel_resolution = render::ESoftwareGiPixelResolution::k1080p;
	}
	extractBoolValue(text, "software_gi_sky_bounce_cache", settings->render_settings.passes.software_gi_sky_bounce_cache);
	extractBoolValue(text, "software_gi_ssgi_fallback", settings->render_settings.passes.software_gi_ssgi_fallback);
	extractBoolValue(text, "software_gi_reproject_hits", settings->render_settings.passes.software_gi_reproject_hits);
	extractBoolValue(text, "software_gi_hit_lighting_cache", settings->render_settings.passes.software_gi_hit_lighting_cache);
	if (extractStringValue(text, "ssgi_trace_method") == "fidelityfx_sssr")
	{
		settings->render_settings.passes.ssgi_trace_method = render::ESsgiTraceMethod::kFidelityFxSssr;
	}
	if (extractStringValue(text, "ssr_trace_method") == "fidelityfx_sssr")
	{
		settings->render_settings.passes.ssr_trace_method = render::ESsgiTraceMethod::kFidelityFxSssr;
	}
	extractBoolValue(text, "software_gi_merge_sky_bounces", settings->render_settings.passes.software_gi_merge_sky_bounces);
	extractBoolValue(text, "software_gi_sun_csm", settings->render_settings.passes.software_gi_sun_csm);
	extractBoolValue(text, "pair_gi_specular_primary_rays", settings->render_settings.passes.pair_gi_specular_primary_rays);
	extractBoolValue(text, "pair_gi_specular_bounces", settings->render_settings.passes.pair_gi_specular_bounces);
	extractBoolValue(text, "pair_gi_specular_shadows", settings->render_settings.passes.pair_gi_specular_shadows);
	extractBoolValue(text, "reuse_shadow_visibility", settings->render_settings.passes.reuse_shadow_visibility);
	const auto ray_compaction = extractStringValue(text, "ray_compaction");
	if (ray_compaction == "off" || ray_compaction == "disabled")
	{
		settings->render_settings.passes.ray_compaction = render::ERayCompactionMode::kDisabled;
	}
	else if (ray_compaction == "any_hit")
	{
		settings->render_settings.passes.ray_compaction = render::ERayCompactionMode::kAnyHit;
	}
	else if (ray_compaction == "all")
	{
		settings->render_settings.passes.ray_compaction = render::ERayCompactionMode::kAll;
	}
	else if (ray_compaction == "primary")
	{
		settings->render_settings.passes.ray_compaction = render::ERayCompactionMode::kPrimary;
	}
	const auto ray_sorting = extractStringValue(text, "ray_sorting");
	if (ray_sorting == "direction")
	{
		settings->render_settings.passes.ray_sorting = render::ERaySortingMode::kDirection;
	}
	else if (ray_sorting == "origin_direction")
	{
		settings->render_settings.passes.ray_sorting = render::ERaySortingMode::kOriginDirection;
	}

	uint32_t render_width = 0;
	if (extractUIntValue(text, "render_width", render_width) && render_width > 0)
	{
		settings->render_settings.render_width = render_width;
	}

	uint32_t render_height = 0;
	if (extractUIntValue(text, "render_height", render_height) && render_height > 0)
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
