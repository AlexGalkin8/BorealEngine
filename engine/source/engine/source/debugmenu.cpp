#include "debugmenu.h"
#include "debug/frametimings.hpp"
#include "debug/graphinspection.hpp"
#include "debug/passcontrols.hpp"
#include "debug/passprofile.hpp"
#include "debug/passsettings.hpp"
#include "debug/widgets.hpp"
#include <engine/render/imguibackend.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/scene/scene.h>
#include <imgui_internal.h>
#include <algorithm>
#include <utility>
#include <filesystem>
#include <cstdlib>


namespace engine {

static constexpr float kDebugMenuFontSize = 15.0f;

// Use the installed fonts without bundling or redistributing Windows font files.
static GraphFonts loadDebugFonts(ImFontAtlas& atlas)
{
	char directory[1024]{};
	size_t length = 0;
	const bool available = getenv_s(&length, directory, sizeof(directory), "SystemRoot") == 0 && length > 1;
	const auto load = [&](const char* file, float pixels)
	{
		ImFontConfig config;
		config.SizePixels = pixels;
		config.OversampleH = 1;
		config.PixelSnapH = true;
		config.RasterizerMultiply = 1.10f;
		config.OversampleV = 1;
		const auto path = std::filesystem::path(directory) / "Fonts" / file;
		std::error_code error;
		if (available && std::filesystem::is_regular_file(path, error))
		{
			if (auto* font = atlas.AddFontFromFileTTF(path.string().c_str(), pixels, &config)) return font;
		}
		return atlas.Fonts.empty() ? atlas.AddFontDefault() : atlas.Fonts.front();
	};
	// ProggyClean is pixel-aligned at 13 px. Use an outline font for larger sizes.
	if (atlas.Fonts.empty()) load("consola.ttf", kDebugMenuFontSize);
	return { load("seguisb.ttf", 18), load("segoeui.ttf", 18), load("consola.ttf", 16), load("consolab.ttf", 17) };
}


void DebugMenu::WindowState::drawMenuItem(const char* label)
{
	if (ImGui::MenuItem(label, nullptr, &open))
	{
		ImGui::MarkIniSettingsDirty();
	}
	pinned &= open;
}


void DebugMenu::configureGui(const std::string& settings_file_name, render::IRenderer& renderer)
{
	ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
	graph_fonts_ = loadDebugFonts(atlas);
	profile_stats_font_ = graph_fonts_.number;
	render::ImGuiBackend::reserveFontScale(kPassMapMaximumZoom);
	configureLayout(settings_file_name);
	auto settings = renderer.getRenderSettings().passes;
	quality_preferences_.restore(settings, renderer.getRenderSettings().ambient_occlusion);
	renderer.setPassSettings(settings);
}


bool DebugMenu::hasVisibleInterface() const
{
#ifdef BOREAL_PROFILING
	if (cpu_map_window_.isVisible(false))
	{
		return true;
	}
#endif
	return visible_ || directional_light_.isVisible(false) || point_lights_.isVisible(false) ||
		profile_stats_.isVisible(false) || imgui_metrics_.isVisible(false) || pass_map_.isVisible(false) ||
		std::any_of(pass_windows_.begin(), pass_windows_.end(), [](const WindowState& window) { return window.isVisible(false); });
}


#ifdef BOREAL_PROFILING
bool DebugMenu::shouldCollectDetailedTimings() const
{
#ifdef BOREAL_DEBUG
	return detailed_timings_enabled_;
#else
	return detailed_timings_enabled_ &&
		(pass_map_.isVisible(visible_) || cpu_map_window_.isVisible(visible_) ||
		(isShowingProfileStats() && timing_trees_visible_) || hasVisiblePassProfile());
#endif
}


bool DebugMenu::shouldCaptureCpuMap() const
{
	return detailed_timings_enabled_ && (pass_map_.isVisible(visible_) || cpu_map_window_.isVisible(visible_) ||
		(isShowingProfileStats() && timing_trees_visible_));
}
#endif


DebugMenu::MenuRequest DebugMenu::draw(scene::Scene& scene, render::IRenderer& renderer)
{
#ifdef BOREAL_PROFILING
	if (shouldCaptureCpuMap() || pass_map_frame_.frozen) collectInspectionFrame(pass_map_frame_, renderer);
	else if (detailed_timings_enabled_)
	{
		pass_map_frame_.history.clear();
		pass_map_frame_.plot = {};
	}
	timing_trees_visible_ = false;
#endif
	MenuRequest request;
	const float menu_height = visible_ ? drawMenuBar(scene, renderer, request) : 0.0f;
	const render::RenderSettings& render_settings = renderer.getRenderSettings();
	drawLightControls(scene);
	DebugFrameTimings frame;
	const bool map_visible = pass_map_.isVisible(visible_);
#ifdef BOREAL_PROFILING
	if (detailed_timings_enabled_ && (map_visible || hasVisiblePassProfile()))
	{
		frame.get();
	}
#endif
	if (map_visible)
	{
		drawPassMap(renderer, scene, quality_preferences_, pass_map_.open, pass_map_.pinned, pass_map_frame_, pass_map_navigation_,
			graph_fonts_);
		pass_map_.pinned &= pass_map_.open;
	}
#ifdef BOREAL_PROFILING
	if (cpu_map_window_.isVisible(visible_))
	{
		ImGui::SetNextWindowSize(ImVec2(980.0f, 480.0f), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowBgAlpha(0.98f);
		if (beginPinnableWindow("CPU Map", cpu_map_window_.open, cpu_map_window_.pinned))
		{
			cpu_map_.draw(pass_map_frame_, detailed_timings_enabled_);
		}
		ImGui::End();
		cpu_map_window_.pinned &= cpu_map_window_.open;
	}
#endif
	for (size_t index = 0; index < pass_windows_.size(); ++index)
	{
		WindowState& window = pass_windows_[index];
		if (!window.isVisible(visible_))
		{
			continue;
		}
		const PassControls& pass = kPasses[index];
#ifdef BOREAL_PROFILING
		drawPassWindow(pass, scene, renderer, window.open, window.pinned, window.advanced_settings,
			quality_preferences_, frame.snapshot, detailed_timings_enabled_, pass_map_frame_.frozen ? &*pass_map_frame_.frozen : nullptr);
#else
		drawPassWindow(pass, scene, renderer, window.open, window.pinned, window.advanced_settings, quality_preferences_);
#endif
		window.pinned &= window.open;
	}
	if (quality_preferences_.discardOverrides(render_settings.passes, render_settings.ambient_occlusion))
	{
		ImGui::MarkIniSettingsDirty();
	}
	drawProfileStats(renderer, menu_height, frame);
	if (imgui_metrics_.isVisible(visible_))
	{
		const DebugWindowTitleStyle title_style;
		ImGui::ShowMetricsWindow(&imgui_metrics_.open);
		if (!imgui_metrics_.open)
		{
			ImGui::MarkIniSettingsDirty();
		}
		imgui_metrics_.pinned &= imgui_metrics_.open;
	}
	return request;
}


#ifdef BOREAL_PROFILING
bool DebugMenu::hasVisiblePassProfile() const
{
	for (size_t index = 0; index < pass_windows_.size(); ++index)
	{
		if ((kPasses[index].gpu_path || kPasses[index].pass == Pass::kGlobalIllumination) && pass_windows_[index].isVisible(visible_))
		{
			return true;
		}
	}
	return false;
}
#endif


float DebugMenu::drawMenuBar(scene::Scene& scene, render::IRenderer& renderer, MenuRequest& request)
{
	const render::RenderSettings& render_settings = renderer.getRenderSettings();
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9.0f, 5.0f));
	ImGui::PushStyleColor(ImGuiCol_MenuBarBg, ImVec4(0.08f, 0.12f, 0.15f, 1.0f));
	ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.13f, 0.34f, 0.35f, 1.0f));
	ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.17f, 0.42f, 0.43f, 1.0f));
	float menu_height = ImGui::GetFrameHeight();
	if (ImGui::BeginMainMenuBar())
	{
		menu_height = ImGui::GetWindowHeight();
		if (ImGui::BeginMenu("View"))
		{
			if (ImGui::MenuItem("Hide debug menu", "F1"))
			{
				visible_ = false;
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Scene", !active_scene_name_.empty() || !scene_names_.empty()))
		{
			request.restart_level = ImGui::MenuItem("Restart Level", nullptr, false, !active_scene_name_.empty());
			if (!scene_names_.empty())
			{
				ImGui::Separator();
			}
			for (const std::string& scene_name : scene_names_)
			{
				const bool active = scene_name == active_scene_name_;
				if (ImGui::MenuItem(scene_name.c_str(), nullptr, active) && !active)
				{
					request.scene_name = scene_name;
				}
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Render"))
		{
			if (ImGui::BeginMenu("Render quality"))
			{
				RenderPassSettings settings = renderer.getRenderSettings().passes;
				if (drawRenderQuality(settings, { Pass::kGlobalIllumination, render_settings.ambient_occlusion, true }, quality_preferences_))
				{
					renderer.setPassSettings(settings);
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Lights"))
			{
				directional_light_.drawMenuItem("Directional Light");
				point_lights_.drawMenuItem("Point lights");
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Environment"))
			{
				float intensity = scene.getDiffuseIblIntensity();
				if (ImGui::SliderFloat("Diffuse IBL intensity", &intensity, 0.0f, scene::kMaxDiffuseIblIntensity,
					"%.2f", ImGuiSliderFlags_AlwaysClamp))
				{
					scene.setDiffuseIblIntensity(intensity);
				}
				ImGui::EndMenu();
			}

			pass_map_.drawMenuItem(kRenderGraphWindowName);
			if (ImGui::BeginMenu("Passes"))
			{
				for (size_t index = 0; index < pass_windows_.size(); ++index)
				{
					if (!isGiPass(kPasses[index].pass))
					{
						pass_windows_[index].drawMenuItem(kPasses[index].name);
					}
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Anti-aliasing"))
			{
				RenderPassSettings settings = renderer.getRenderSettings().passes;
				const int current = settings.postprocess.anti_aliasing.fxaa ? 1 : (settings.postprocess.anti_aliasing.taa ? 2 : 0);
				const char* modes[] = { "Off", "FXAA", "TAA" };
				for (int mode = 0; mode < static_cast<int>(std::size(modes)); ++mode)
				{
					if (ImGui::MenuItem(modes[mode], nullptr, mode == current))
					{
						settings.postprocess.anti_aliasing.fxaa = mode == 1;
						settings.postprocess.anti_aliasing.taa = mode == 2;
						renderer.setPassSettings(settings);
					}
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Lighting model"))
			{
				using render::ELightingModel;
				struct LightingModel
				{
					const char* label;
					ELightingModel model;
				};
				static constexpr LightingModel kLightingModels[] = {
					{ "Diffuse", ELightingModel::kDiffuse },
					{ "Blinn-Phong", ELightingModel::kBlinnPhong },
					{ "PBR", ELightingModel::kPBR },
				};
				for (const LightingModel& lighting : kLightingModels)
				{
					if (ImGui::MenuItem(lighting.label, nullptr, render_settings.lighting_model == lighting.model))
					{
						renderer.setLightingModel(lighting.model);
					}
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Debug view"))
			{
				for (const render::DebugRenderViewEntry& view : render::kDebugRenderViews)
				{
					const bool selected = render_settings.debug_view == view.mode && renderer.getPassResourcePreview() == Resource::kNone;
					if (ImGui::MenuItem(view.label, nullptr, selected))
					{
						renderer.setDebugView(view.mode);
					}
				}
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Engine"))
		{
			profile_stats_.drawMenuItem("Profile Stats");
#ifdef BOREAL_PROFILING
			cpu_map_window_.drawMenuItem("CPU Map");
			ImGui::MenuItem("Collect detailed timings", nullptr, &detailed_timings_enabled_);
			ImGui::SetItemTooltip("Collect timing zones for Timing Trees, CPU Map, and pass profiles.");
#endif
			if (ImGui::MenuItem("Pause when unfocused", nullptr, pause_on_focus_lost_))
			{
				pause_on_focus_lost_ = !pause_on_focus_lost_;
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Tools"))
		{
			imgui_metrics_.drawMenuItem("ImGui Metrics");
			if (ImGui::MenuItem("Pin ImGui Metrics", nullptr, &imgui_metrics_.pinned, imgui_metrics_.open))
			{
				ImGui::MarkIniSettingsDirty();
			}
			if (ImGui::MenuItem("Capture frame", nullptr, false, render_device_.hasFrameCapturer()))
			{
				render_device_.requestFrameCapture();
			}
			ImGui::EndMenu();
		}
		request.reload_shaders = ImGui::Button("Reload Shaders");
		ImGui::SetItemTooltip("Recompile shaders with changed source files or includes. Check Output for diagnostics.");
		ImGui::EndMainMenuBar();
	}
	ImGui::PopStyleColor(3);
	ImGui::PopStyleVar();
	return menu_height;
}

}  // namespace engine
