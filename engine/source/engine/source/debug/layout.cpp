#include "../debugmenu.h"
#include "passcontrols.hpp"
#include <imgui_internal.h>
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <span>
#include <type_traits>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")


namespace engine {

static constexpr std::pair<const char*, const char*> kRenamedWindows[] = {
	{ "Pass Map", kRenderGraphWindowName },
	{ "Global Illumination", "Indirect Diffuse" },
	{ "Software Specular Reflections", "Indirect Specular" },
};
static constexpr char kDebugLayoutSettingsType[] = "BorealDebug";
static constexpr char kRenderQualityName[] = "Render Quality";
static constexpr char kProfileModeSettingsName[] = "Profile Stats Mode";
static constexpr char kPassMapSettingsName[] = "Render Graph View";


static std::string getDebugLayoutPath(const std::string& settings_file_name)
{
	namespace fs = std::filesystem;
	PWSTR local_app_data = nullptr;
	if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)))
	{
		return {};
	}
	const fs::path layout_dir = fs::path(local_app_data) / L"BorealEngine" / L"DebugMenu";
	CoTaskMemFree(local_app_data);
	std::error_code error;
	fs::create_directories(layout_dir, error);
	if (error)
	{
		return {};
	}

	const fs::path project_settings = fs::weakly_canonical(utility::translateStringToWString(settings_file_name), error);
	if (error)
	{
		return {};
	}
	const std::string key = utility::translateWStringToString(project_settings.generic_wstring());
	uint64_t hash = 14695981039346656037ull;
	for (unsigned char byte : key)
	{
		hash = (hash ^ byte) * 1099511628211ull;
	}
	const fs::path path = layout_dir / std::format(L"{:016x}.ini", hash);
	return utility::translateWStringToString(path.wstring());
}


static void readPassMapCanvasSettings(std::string_view text, PassMapNavigation& view)
{
	std::array<float, 3> values{};
	for (float& value : values)
	{
		const size_t separator = text.find(' ');
		const std::string_view field = text.substr(0, separator);
		const char* end = field.data() + field.size();
		const auto result = std::from_chars(field.data(), end, value);
		if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value))
		{
			return;
		}
		text.remove_prefix(separator == std::string_view::npos ? text.size() : separator + 1);
	}
	if (text.empty())
	{
		view.zoom = std::clamp(values[0], kPassMapMinimumZoom, kPassMapMaximumZoom);
		view.offset_x = values[1];
		view.offset_y = values[2];
	}
}


static void readPassMapSettings(PassMapNavigation& navigation, std::string_view line)
{
	const size_t separator = line.find('=');
	if (separator == std::string_view::npos)
	{
		return;
	}
	const std::string_view key = line.substr(0, separator);
	const std::string_view value = line.substr(separator + 1);
	if (key == "FrameCanvas")
	{
		readPassMapCanvasSettings(value, navigation);
		navigation.fit_pending = false;
	}
	else if (key == "FitPending") navigation.fit_pending = value == "1";
	else if (key == "AllLinks") navigation.all_links = value == "1";
	else if (key == "SyncOnly") navigation.sync_only = value == "1";
	else if (key == "Focus") navigation.focus = value;
	else if (key == "Expanded" && !value.empty()) navigation.expanded.emplace(value);
}


static void writePassMapSettings(const PassMapNavigation& navigation, ImGuiTextBuffer& output)
{
	output.appendf("[%s][%s]\nFrameCanvas=%f %f %f\nAllLinks=%d\n", kDebugLayoutSettingsType, kPassMapSettingsName,
		navigation.zoom, navigation.offset_x, navigation.offset_y, navigation.all_links ? 1 : 0);
	if (navigation.fit_pending) output.append("FitPending=1\n");
	output.appendf("SyncOnly=%d\nFocus=%s\n", navigation.sync_only, navigation.focus.c_str());
	for (const auto& key : navigation.expanded) output.appendf("Expanded=%s\n", key.c_str());
	output.append("\n");
}


static void readWindowOption(DebugWindowState& window, std::string_view key, std::string_view value)
{
	const auto number = [&](auto& target, int maximum)
	{
		using T = std::remove_reference_t<decltype(target)>;
		T parsed{};
		const auto end = value.data() + value.size();
		const auto result = std::from_chars(value.data(), end, parsed);
		if (result.ec == std::errc{} && result.ptr == end && parsed >= 0 && parsed <= static_cast<T>(maximum))
			target = parsed;
	};
	if (key == "Tab")
	{
		window.tab = value;
		window.restore_tab = !value.empty();
	}
	else if (key == "Node") window.selected_node = value;
	else if (key == "Child") number(window.child, 65535);
	else if (key == "Shader") number(window.shader, 65535);
	else if (key == "Stage") number(window.resource_stage, 3);
	else if (key == "ByStage") window.by_stage = value == "1";
	else if (key == "SizeUnit") number(window.size_unit, 4);
	else if (key == "TextureSize") number(window.texture_size, 1);
	else if (key == "Traversal") window.sample_traversal = value == "1";
	else if (key == "CpuRecording") window.cpu_recording = value == "1";
	else if (key == "ByFrame") window.timing.by_frame = value == "1";
	else if (key == "FrameRange") number(window.timing.frame_range, 5);
	else if (key == "TimeRange") number(window.timing.range, 3);
	else if (key == "FixedScale") window.timing.fixed_scale = value == "1";
	else if (key == "Scale") number(window.timing.scale, 10000);
}


static void writeWindowOptions(const DebugWindowState& window, ImGuiTextBuffer& output)
{
	if (!window.tab.empty()) output.appendf("Tab=%s\n", window.tab.c_str());
	if (!window.selected_node.empty()) output.appendf("Node=%s\n", window.selected_node.c_str());
	if (window.child) output.appendf("Child=%d\n", window.child);
	if (window.shader) output.appendf("Shader=%d\n", window.shader);
	if (window.resource_stage) output.appendf("Stage=%d\n", window.resource_stage);
	if (window.by_stage) output.append("ByStage=1\n");
	if (window.size_unit) output.appendf("SizeUnit=%d\n", window.size_unit);
	if (window.texture_size) output.appendf("TextureSize=%d\n", window.texture_size);
	if (window.sample_traversal) output.append("Traversal=1\n");
	if (window.cpu_recording) output.append("CpuRecording=1\n");
	const auto& timing = window.timing;
	if (!timing.by_frame) output.append("ByFrame=0\n");
	if (timing.frame_range != 3) output.appendf("FrameRange=%d\n", timing.frame_range);
	if (timing.range != 2) output.appendf("TimeRange=%d\n", timing.range);
	if (timing.fixed_scale) output.appendf("FixedScale=1\nScale=%f\n", timing.scale);
}

// Only remember edits made while drawing the menu. Scene data, including EV,
// and application-selected defaults are not part of the window layout.
template<class Settings, class Visit>
static void visitRenderOptions(Settings& current, const render::RenderSettings& previous, Visit visit)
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
		visit("indirect_diffuse.rays_per_pixel", value.rays_per_pixel, old.rays_per_pixel, 1, 16);
		visit("indirect_diffuse.brdf_bounces", value.brdf_bounces, old.brdf_bounces);
		visit("indirect_diffuse.bounces", value.bounces, old.bounces, 1, 6);
		visit("indirect_diffuse.resolution", value.resolution, old.resolution, 0, 16);
		visit("indirect_diffuse.denoiser", value.denoiser, old.denoiser, 0, 2);
		visit("indirect_diffuse.sky_visibility", value.sky_visibility, old.sky_visibility);
		visit("indirect_diffuse.sky_nrd_relax", value.sky_nrd_relax, old.sky_nrd_relax);
		visit("indirect_diffuse.sky_trace_distance", value.sky_trace_distance, old.sky_trace_distance, 0, 10000);
		visit("indirect_diffuse.ssgi_noise_pattern", value.ssgi_noise_pattern, old.ssgi_noise_pattern, 0, 1);
		visit("indirect_diffuse.ssgi_trace_method", value.ssgi_trace_method, old.ssgi_trace_method, 0, 1);
		visit("indirect_diffuse.ssgi_temporal", value.ssgi_temporal, old.ssgi_temporal);
		visit("indirect_diffuse.ssgi_ray_count", value.ssgi_ray_count, old.ssgi_ray_count, 4, 32);
		visit("indirect_diffuse.ssgi_max_trace_distance", value.ssgi_max_trace_distance, old.ssgi_max_trace_distance, .2, 20);
	}

	{
		auto& value = current.passes.indirect_specular;
		const auto& old = previous.passes.indirect_specular;
		visit("indirect_specular.ssr", value.ssr, old.ssr);
		visit("indirect_specular.software_specular", value.software_specular, old.software_specular);
		visit("indirect_specular.ssr_fallback", value.ssr_fallback, old.ssr_fallback);
		visit("indirect_specular.resolution", value.resolution, old.resolution, 0, 16);
		visit("indirect_specular.anti_aliasing", value.anti_aliasing, old.anti_aliasing);
		visit("indirect_specular.ssr_noise_pattern", value.ssr_noise_pattern, old.ssr_noise_pattern, 0, 1);
		visit("indirect_specular.ssr_trace_method", value.ssr_trace_method, old.ssr_trace_method, 0, 1);
		visit("indirect_specular.ssr_step_count", value.ssr_step_count, old.ssr_step_count, 16, 256);
		visit("indirect_specular.ssr_max_trace_distance", value.ssr_max_trace_distance, old.ssr_max_trace_distance, .05, 20);
	}

	{
		auto& value = current.passes.ray_tracing;
		const auto& old = previous.passes.ray_tracing;
		visit("ray_tracing.hit_lighting_cache", value.hit_lighting_cache, old.hit_lighting_cache);
		visit("ray_tracing.sun_csm", value.sun_csm, old.sun_csm);
		visit("ray_tracing.sky_bounce_cache", value.sky_bounce_cache, old.sky_bounce_cache);
		visit("ray_tracing.compaction", value.compaction, old.compaction, 0, 1);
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


void DebugMenu::rememberRenderOptions(const render::RenderSettings& current, const render::RenderSettings& previous)
{
	visitRenderOptions(current, previous, [&](const char* key, auto value, auto old, double = 0, double = 1)
	{
		if (value == old) return;
		if constexpr (std::is_floating_point_v<decltype(value)>) render_options_[key] = std::format("{}", value);
		else render_options_[key] = std::to_string(static_cast<int>(value));
		ImGui::MarkIniSettingsDirty();
	});
}


void DebugMenu::restoreRenderOptions(render::IRenderer& renderer)
{
	auto settings = renderer.getRenderSettings();
	visitRenderOptions(settings, renderer.getRenderSettings(), [&](const char* key, auto& target, auto, double low = 0, double high = 1)
	{
		const auto found = render_options_.find(key);
		if (found == render_options_.end()) return;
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
	});
	auto& rays = settings.passes.ray_tracing;
	if (std::ranges::find(render::kRayTracingClusterTriangleCounts, rays.cluster_triangles) == std::end(render::kRayTracingClusterTriangleCounts))
		rays.cluster_triangles = render::kDefaultRayTracingClusterTriangles;
	if (std::ranges::find(render::kRayTracingLeafTriangleCounts, rays.leaf_triangles) == std::end(render::kRayTracingLeafTriangleCounts)) rays.leaf_triangles = 1;
	renderer.setAmbientOcclusion(settings.ambient_occlusion);
	renderer.setTaaImplementation(settings.taa_implementation);
	renderer.setLightingModel(settings.lighting_model);
	renderer.setPassSettings(settings.passes);
}



static void resetWindowLayout(const char* name)
{
	ImGui::ClearWindowSettings(name);
	ImGuiContext& context = *ImGui::GetCurrentContext();
	ImGuiWindow* root = ImGui::FindWindowByName(name);
	if (root)
	{
		for (ImGuiWindow* window : context.Windows)
		{
			if (window != root && window->RootWindow != root) continue;
			window->Collapsed = false;
			window->Scroll = {};
			window->StateStorage.Clear();
		}
	}
}



void DebugMenu::resetSettings(render::IRenderer& renderer, bool all)
{
	// Standalone Debug Menu has its own ImGui context, separate from the editor.
	// Clear table widths even for child windows and shaders not visited this run.
	ImGuiContext* context = ImGui::GetCurrentContext();
	if (ImGuiSettingsHandler* tables = ImGui::FindSettingsHandler("Table"))
	{
		tables->ClearAllFn(context, tables);
		for (int index = 0; index < context->Tables.GetMapSize(); ++index)
		{
			if (ImGuiTable* table = context->Tables.TryGetMapData(index)) table->IsResetAllRequest = true;
		}
	}
	const auto clear = [](WindowState& state, const char* name, const char* tab = nullptr)
	{
		resetWindowLayout(name);
		state = {};
		if (tab)
		{
			state.tab = tab;
			state.restore_tab = true;
		}
	};
	clear(directional_light_, "Directional light");
	clear(point_lights_, "Point lights");
	clear(profile_stats_, "Profile Stats", "Frame Timing");
	clear(pass_map_, kRenderGraphWindowName, "Settings");
	ray_tracing_ = {};
	resetWindowLayout(kRayTracingWindowName);
	for (const auto& entry : kRenamedWindows) ImGui::ClearWindowSettings(entry.first);
	resetWindowLayout("###Graph node inspector");
	for (size_t i = 0; i < pass_windows_.size(); ++i)
		clear(pass_windows_[i], kPasses[i].name, "Settings");
	pass_map_navigation_ = {};
	pass_map_navigation_.fit_pending = true;
	pass_map_frame_ = {};
	resetProfileView();
	target_viewer_ = false;
	pixel_inspector_ = false;
	renderer.setTargetViewerEnabled(false);
	renderer.inspectPixel(std::nullopt);
	renderer.setDebugView(all ? initial_settings_.debug_view : render::EDebugRenderView::kFinal);
	simple_memory_open_ = false;
	memory_peak_ = false;
	resource_filter_[0] = 0;
	advanced_width_ = 820.f;
	advanced_height_ = 540.f;
	if (all)
	{
		render_options_.clear();
		quality_preferences_ = {};
		pause_on_focus_lost_ = false;
		auto_scale_ = true;
		manual_scale_percent_ = 100;
		show_point_light_positions_ = false;
		show_point_light_radius_ = false;
		point_light_guide_number_ = 1;
		detailed_timings_enabled_ = true;
		render::RenderPassSettings passes = initial_settings_.passes;
		passes.postprocess.exposure.ev = renderer.getRenderSettings().passes.postprocess.exposure.ev;
		renderer.setAmbientOcclusion(initial_settings_.ambient_occlusion);
		renderer.setTaaImplementation(initial_settings_.taa_implementation);
		renderer.setLightingModel(initial_settings_.lighting_model);
		renderer.setPassSettings(passes);
		renderer.setRayTraceStatsEnabled(false);
	}
	ImGui::MarkIniSettingsDirty();
}


bool DebugMenu::confirmReset(render::IRenderer& renderer)
{
	if (reset_request_ == EReset::kNone) return false;
	const bool all = reset_request_ == EReset::kAll;
	const char* title = all ? "Reset All Settings" : "Reset Layout";
	if (!ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
	bool reset = false;
	if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::min(34.f * ImGui::GetFontSize(), ImGui::GetMainViewport()->WorkSize.x * .85f));
		ImGui::TextUnformatted("Close and unpin debug windows and reset their layout and views?");
		if (all) ImGui::TextUnformatted("Render overrides and diagnostic preferences will also be reset.");
		else ImGui::TextDisabled("Render settings will be kept.");
		ImGui::PopTextWrapPos();
		ImGui::Separator();
		if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
		{
			reset_request_ = EReset::kNone;
			ImGui::CloseCurrentPopup();
		}
		ImGui::SetItemDefaultFocus();
		ImGui::SameLine();
		if (ImGui::Button(title))
		{
			reset = true;
			reset_request_ = EReset::kNone;
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
	if (reset) resetSettings(renderer, all);
	return reset;
}


void DebugMenu::configureLayout(const std::string& settings_file_name)
{
	layout_ini_path_ = getDebugLayoutPath(settings_file_name);
	if (layout_ini_path_.empty())
	{
		return;
	}

	ImGuiSettingsHandler handler;
	handler.TypeName = kDebugLayoutSettingsType;
	handler.TypeHash = ImHashStr(handler.TypeName);
	handler.UserData = this;
	handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler* settings, const char* name) -> void*
	{
		DebugMenu& menu = *static_cast<DebugMenu*>(settings->UserData);
		if (std::string_view(name) == "Render Options") return &menu.render_options_;
		if (std::string_view(name) == kRenderQualityName)
		{
			return &menu.quality_preferences_;
		}
		if (std::string_view(name) == kProfileModeSettingsName)
		{
			return menu.statistics_.get();
		}
		if (std::string_view(name) == kPassMapSettingsName || std::string_view(name) == "Pass Map View")
		{
			return &menu.pass_map_navigation_;
		}
		return menu.findWindowState(name);
	};
	handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler* settings, void* entry, const char* text)
	{
		DebugMenu& menu = *static_cast<DebugMenu*>(settings->UserData);
		const std::string_view line = text;
		if (entry == &menu.render_options_)
		{
			const auto split = line.find('=');
			if (split != std::string_view::npos && split > 0 && line.size() < 128)
				menu.render_options_[std::string(line.substr(0, split))] = line.substr(split + 1);
			return;
		}
		if (entry == &menu.quality_preferences_)
		{
			menu.quality_preferences_.read(line);
			return;
		}
		if (entry == menu.statistics_.get())
		{
			const auto read_int = [&](std::string_view key, int min_value, int max_value, auto& target)
			{
				if (!line.starts_with(key)) return;
				int value{};
				const auto end = line.data() + line.size();
				const auto parsed = std::from_chars(line.data() + key.size(), end, value);
				if (parsed.ec == std::errc{} && parsed.ptr == end && min_value <= value && value <= max_value)
					target = static_cast<std::remove_reference_t<decltype(target)>>(value);
			};
			read_int("Width=", 550, 16384, menu.advanced_width_);
			read_int("Height=", 310, 16384, menu.advanced_height_);
			read_int("ManualScale=", kMinimumScale, kMaximumScale, menu.manual_scale_percent_);
			if (line == "AutoScale=0" || line == "AutoScale=1") menu.auto_scale_ = line.back() == '1';
			if (line.starts_with("Filter=") && line.size() - 7 < sizeof(menu.resource_filter_))
				strcpy_s(menu.resource_filter_, text + 7);
			if (line.starts_with("Peak=")) menu.memory_peak_ = line == "Peak=1";
			if (line.starts_with("PauseUnfocused=")) menu.pause_on_focus_lost_ = line == "PauseUnfocused=1";
			if (line.starts_with("Detailed=")) menu.detailed_timings_enabled_ = line == "Detailed=1";
			if (line.starts_with("MemoryOpen=")) menu.simple_memory_open_ = line == "MemoryOpen=1";
			if (line == "Advanced=0" || line == "Advanced=1")
			{
				menu.setProfileAdvanced(line.back() == '1');
			}
			return;
		}
		if (entry == &menu.pass_map_navigation_)
		{
			readPassMapSettings(menu.pass_map_navigation_, line);
			return;
		}
		WindowState& window = *static_cast<WindowState*>(entry);
		if (entry == &menu.ray_tracing_)
		{
			auto& rays = menu.ray_tracing_;
			if (line.starts_with("Counters=")) rays.counters = line == "Counters=1";
			if (line.starts_with("Previews=")) rays.previews = line == "Previews=1";
			if (line.starts_with("Collapsed="))
			{
				int mask = 0;
				const auto end = line.data() + line.size();
				const auto parsed = std::from_chars(line.data() + 10, end, mask);
				if (parsed.ec == std::errc{} && parsed.ptr == end && mask >= 0 && mask < 16) rays.collapsed = mask;
			}
		}
		if (entry == &menu.point_lights_)
		{
			if (line.starts_with("Positions=")) menu.show_point_light_positions_ = line == "Positions=1";
			if (line.starts_with("Radius=")) menu.show_point_light_radius_ = line == "Radius=1";
			if (line.starts_with("Guide="))
			{
				int guide{};
				const auto end = line.data() + line.size();
				const auto parsed = std::from_chars(line.data() + 6, end, guide);
				if (parsed.ec == std::errc{} && parsed.ptr == end && guide > 0) menu.point_light_guide_number_ = guide;
			}
		}
		if (line == "Open=0" || line == "Open=1")
		{
			window.open = line.back() == '1';
		}
		else if (line == "Pinned=0" || line == "Pinned=1")
		{
			window.pinned = line.back() == '1';
		}
		else if (line == "AdvancedSettings=0" || line == "AdvancedSettings=1")
		{
			window.advanced_settings = line.back() == '1';
		}
		else if (const auto split = line.find('='); split != std::string_view::npos)
		{
			readWindowOption(window, line.substr(0, split), line.substr(split + 1));
		}
	};
	handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* settings, ImGuiTextBuffer* output)
	{
		const DebugMenu& menu = *static_cast<DebugMenu*>(settings->UserData);
		output->appendf("[%s][Render Options]\n", kDebugLayoutSettingsType);
		for (const auto& [key, value] : menu.render_options_) output->appendf("%s=%s\n", key.c_str(), value.c_str());
		output->append("\n");
		output->appendf("[%s][%s]\n", kDebugLayoutSettingsType, kRenderQualityName);
		for (const auto& entry : menu.quality_preferences_.entries)
		{
			if (entry.quality != ERenderQuality::kCustom)
			{
				output->appendf("%s=%s\n", entry.key, RenderQualityPreferences::kLabels[static_cast<size_t>(entry.quality)]);
			}
		}
		output->append("\n");
		const auto write_window = [output, &menu](const char* name, const WindowState& window)
		{
			output->appendf("[%s][%s]\nOpen=%d\nPinned=%d\n", kDebugLayoutSettingsType, name, window.open, window.open && window.pinned);
			if (&window == &menu.ray_tracing_)
				output->appendf("Counters=%d\nPreviews=%d\nCollapsed=%d\n",
					menu.ray_tracing_.counters, menu.ray_tracing_.previews, menu.ray_tracing_.collapsed);
			if (&window == &menu.point_lights_)
				output->appendf("Positions=%d\nRadius=%d\nGuide=%d\n", menu.show_point_light_positions_,
					menu.show_point_light_radius_, menu.point_light_guide_number_);
			writeWindowOptions(window, *output);
			if (window.advanced_settings)
			{
				output->appendf("AdvancedSettings=1\n");
			}
			output->append("\n");
		};
		write_window("Directional light", menu.directional_light_);
		write_window("Point lights", menu.point_lights_);
		write_window(kRenderGraphWindowName, menu.pass_map_);
		write_window(kRayTracingWindowName, menu.ray_tracing_);
		writePassMapSettings(menu.pass_map_navigation_, *output);
		write_window("Profile Stats", menu.profile_stats_);
		for (size_t index = 0; index < menu.pass_windows_.size(); ++index)
		{
			if (!isGiPass(kPasses[index].pass))
			{
				write_window(kPasses[index].name, menu.pass_windows_[index]);
			}
		}
		output->appendf("[%s][%s]\nAdvanced=%d\nMemoryOpen=%d\nWidth=%.0f\nHeight=%.0f\n", kDebugLayoutSettingsType,
			kProfileModeSettingsName, menu.isProfileAdvanced(), menu.simple_memory_open_, menu.advanced_width_, menu.advanced_height_);
		output->appendf("Filter=%s\nPeak=%d\nPauseUnfocused=%d\n", menu.resource_filter_, menu.memory_peak_, menu.pause_on_focus_lost_);
		output->appendf("Detailed=%d\n", menu.detailed_timings_enabled_);
		output->appendf("AutoScale=%d\nManualScale=%d\n", menu.auto_scale_, menu.manual_scale_percent_);
		output->append("\n");
	};
	ImGui::AddSettingsHandler(&handler);
	ImGui::GetIO().IniFilename = layout_ini_path_.c_str();
	ImGui::LoadIniSettingsFromDisk(layout_ini_path_.c_str());
	for (const auto& [old_name, new_name] : kRenamedWindows)
	{
		const ImGuiWindowSettings* previous = ImGui::FindWindowSettingsByID(ImHashStr(old_name));
		if (previous && !ImGui::FindWindowSettingsByID(ImHashStr(new_name)))
		{
			// Creating an entry can relocate the settings storage.
			const ImGuiWindowSettings saved = *previous;
			ImGuiWindowSettings& current = *ImGui::CreateNewWindowSettings(new_name);
			current.Pos = saved.Pos;
			current.Size = saved.Size;
			current.Collapsed = saved.Collapsed;
		}
	}
}


DebugMenu::WindowState* DebugMenu::findWindowState(std::string_view name)
{
	const std::pair<std::string_view, WindowState*> windows[] = {
		{ "Directional light", &directional_light_ },
		{ "Point lights", &point_lights_ },
		{ kRenderGraphWindowName, &pass_map_ },
		{ kRayTracingWindowName, &ray_tracing_ },
		{ "Pass Map", &pass_map_ },
		{ "Profile Stats", &profile_stats_ },
	};
	for (const auto& [label, window] : windows)
	{
		if (label == name)
		{
			return window;
		}
	}
	for (size_t index = 0; index < pass_windows_.size(); ++index)
	{
		const PassControls& pass = kPasses[index];
		if (!isGiPass(pass.pass) && (pass.name == name || (pass.pass == Pass::kSsao && name == "SSAO") ||
			(pass.pass == Pass::kGlobalIllumination && name == "Global Illumination") ||
			(pass.pass == Pass::kSoftwareSpecular && name == "Software Specular Reflections")))
		{
			return &pass_windows_[index];
		}
	}
	return nullptr;
}

}  // namespace engine
