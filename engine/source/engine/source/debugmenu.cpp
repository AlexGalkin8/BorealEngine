#include "debugmenu.h"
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
#include <cmath>
#include <utility>
#include <filesystem>
#include <cstdlib>


namespace engine {

static constexpr float kDebugMenuFontSize = 15.0f;

// Use the installed fonts without bundling or redistributing Windows font files.
static GraphFonts loadDebugFonts(ImFontAtlas& atlas, ImFont*& bar, ImFont*& item, ImFont*& stats)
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
	stats = load("consola.ttf", 18);
	bar = load("seguisb.ttf", 22);
	item = load("segoeui.ttf", 20);
	return { load("seguisb.ttf", 18), load("segoeui.ttf", 18), load("consola.ttf", 16), load("consolab.ttf", 17) };
}


bool DebugWindowState::beginTab(const char* label)
{
	const bool restore = restore_tab && tab == label;
	if (restore) restore_tab = false;
	const bool active = ImGui::BeginTabItem(label, nullptr, restore ? ImGuiTabItemFlags_SetSelected : 0);
	if (active && !restore_tab && tab != label)
	{
		tab = label;
		ImGui::MarkIniSettingsDirty();
	}
	return active;
}


void DebugWindowState::drawMenuItem(const char* label)
{
	if (ImGui::MenuItem(label, nullptr, &open))
	{
		ImGui::MarkIniSettingsDirty();
	}
	pinned &= open;
	if (!open) plot.reset();
}


void DebugMenu::configureGui(const std::string& settings_file_name, render::IRenderer& renderer)
{
	ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
	graph_fonts_ = loadDebugFonts(atlas, menu_bar_font_, menu_item_font_, stats_font_);
	render::ImGuiBackend::reserveFontScale(kPassMapMaximumZoom);
	initial_settings_ = renderer.getRenderSettings();
	configureLayout(settings_file_name);
	auto settings = renderer.getRenderSettings().passes;
	quality_preferences_.restore(settings, renderer.getRenderSettings().ambient_occlusion);
	renderer.setPassSettings(settings);
	if (!render_options_.empty()) restoreRenderOptions(renderer);
}


float DebugMenu::getUiScale(uint32_t width, uint32_t height) const
{
	if (!auto_scale_) return manual_scale_percent_ / 100.f;
	// The shorter relative dimension limits scaling on ultrawide and portrait displays.
	const float ratio = std::min(width / 1920.f, height / 1080.f);
	return std::clamp(std::round(ratio * 20.f) / 20.f, 1.f, kMaximumScale / 100.f);
}


bool DebugMenu::hasVisibleInterface() const
{
	return visible_ || directional_light_.isVisible(false) || point_lights_.isVisible(false) ||
		profile_stats_.isVisible(false) || pass_map_.isVisible(false) ||
		std::any_of(pass_windows_.begin(), pass_windows_.end(), [](const WindowState& window) { return window.isVisible(false); });
}


void DebugMenu::toggle()
{
	if (reset_request_ != EReset::kNone) return;
	visible_ = !visible_;
	if (!hasVisibleInterface()) clearTimingHistory();
}


void DebugMenu::clearTimingHistory()
{
	pass_map_frame_.history.clear();
	pass_map_.plot.reset();
	for (WindowState& window : pass_windows_) window.plot.reset();
}


#ifdef BOREAL_PROFILING
bool DebugMenu::shouldCollectDetailedTimings() const
{
#ifdef BOREAL_DEBUG
	return detailed_timings_enabled_;
#else
	return detailed_timings_enabled_ &&
		(visible_ || pass_map_.isVisible(visible_) || hasVisiblePassProfile());
#endif
}


bool DebugMenu::shouldCaptureFrameDiagnostics() const
{
	return detailed_timings_enabled_ && (visible_ || pass_map_.isVisible(visible_) || hasVisiblePassProfile());
}
#endif


DebugMenu::MenuRequest DebugMenu::draw(scene::Scene& scene, render::IRenderer& renderer)
{
#ifdef BOREAL_PROFILING
	if (shouldCaptureFrameDiagnostics() || pass_map_frame_.frozen) collectInspectionFrame(pass_map_frame_, renderer);
	else clearTimingHistory();
#endif
	MenuRequest request;
	const auto previous = renderer.getRenderSettings();
	const float menu_height = visible_ ? drawMenuBar(scene, renderer, request) : 0.0f;
	const render::RenderSettings& render_settings = renderer.getRenderSettings();
	const DebugWindowStyle window_style(render::ImGuiBackend::getFontForScale(graph_fonts_.label));
	const bool resetting = visible_ && confirmReset(renderer);
	drawLightControls(scene);
#ifdef BOREAL_PROFILING
	const bool detailed = detailed_timings_enabled_;
#else
	const bool detailed = false;
#endif
	drawPassMap(renderer, scene, quality_preferences_, pass_map_, pass_windows_, visible_, detailed,
		pass_map_frame_, pass_map_navigation_, graph_fonts_);
	if (quality_preferences_.discardOverrides(render_settings.passes, render_settings.ambient_occlusion))
	{
		ImGui::MarkIniSettingsDirty();
	}
	if (!resetting) rememberRenderOptions(renderer.getRenderSettings(), previous);
	drawProfileStats(renderer, menu_height);
	if (!hasVisibleInterface()) clearTimingHistory();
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


namespace {

constexpr ImU32 kMenuAccent = IM_COL32(124, 195, 255, 255);
constexpr ImU32 kMenuMint = IM_COL32(117, 223, 194, 255);
constexpr ImU32 kMenuMuted = IM_COL32(161, 183, 202, 255);


enum class EMenuIcon { kGraph, kPasses, kView, kQuality, kEdges, kLights, kEnvironment, kModel };


// Compact version of media/boreal.svg. Draw it in the menu's existing ImGui batch.
void drawBorealMark()
{
	ImDrawList& draw = *ImGui::GetWindowDrawList();
	const float size = std::round(ImGui::GetFontSize() * 1.18f);
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const ImVec2 center(origin.x + size / 2.f, origin.y + ImGui::GetFrameHeight() / 2.f);
	const float radius = size / 2.f;
	const auto point = [&](float x, float y)
	{
		return ImVec2(center.x + (x - 160.f) * size / 320.f, center.y + (y - 160.f) * size / 320.f);
	};

	const int first = draw.VtxBuffer.Size;
	draw.AddCircleFilled(center, radius, IM_COL32_WHITE);
	ImGui::ShadeVertsLinearColorGradientKeepAlpha(&draw, first, draw.VtxBuffer.Size, point(50, 16), point(122, 104),
		IM_COL32(36, 221, 176, 255), IM_COL32(4, 29, 44, 255));

	draw.PathArcTo(center, radius, IM_PI + 0.161f, IM_PI + 0.644f, 3);
	draw.PathBezierCubicCurveTo(point(92, 50), point(134, 91), point(204, 126));
	draw.PathBezierCubicCurveTo(point(248, 148), point(288, 158), point(318, 136));
	draw.PathLineTo(point(320, 166));
	draw.PathBezierCubicCurveTo(point(281, 201), point(219, 183), point(148, 149));
	draw.PathBezierCubicCurveTo(point(86, 119), point(33, 119), point(0, 160));
	draw.PathFillConcave(IM_COL32(42, 239, 200, 255));

	constexpr ImU32 snow = IM_COL32(240, 250, 255, 255);
	const ImVec2 star[] = {
		point(222, 33), point(233, 59), point(259, 70), point(233, 81),
		point(222, 107), point(211, 81), point(185, 70), point(211, 59)
	};
	draw.AddConcavePolyFilled(star, IM_ARRAYSIZE(star), snow);
	draw.PathLineTo(point(48, 190));
	draw.PathLineTo(point(138, 190));
	draw.PathLineTo(point(175, 224));
	draw.PathLineTo(point(233, 253));
	draw.PathArcTo(center, radius, 0.495f, 2.757f, 14);
	draw.PathFillConcave(snow);
	ImGui::Dummy({ size, ImGui::GetFrameHeight() });
}


void drawMenuIcon(ImDrawList& draw, ImVec2 origin, EMenuIcon icon)
{
	const auto point = [&](float x, float y) { return ImVec2(origin.x + x, origin.y + y); };
	const auto line = [&](float x, float y, float u, float v) { draw.AddLine(point(x, y), point(u, v), kMenuAccent, 1.5f); };
	switch (icon)
	{
	case EMenuIcon::kGraph:
		line(3, 9, 13, 4);
		line(3, 9, 13, 14);
		for (auto center : { point(3, 9), point(13, 4), point(13, 14) }) draw.AddCircleFilled(center, 2.4f, kMenuAccent);
		break;
	case EMenuIcon::kPasses:
		for (float y : { 4.f, 9.f, 14.f })
		{
			line(1, y, 3, y);
			line(6, y, 16, y);
		}
		break;
	case EMenuIcon::kView:
		draw.AddRect(point(1, 3), point(16, 13), kMenuAccent, 2, 0, 1.5f);
		line(5, 16, 12, 16);
		break;
	case EMenuIcon::kQuality:
		for (int i = 0; i < 3; ++i)
			draw.AddRectFilled(point(1.f + i * 6.f, 11.f - i * 4.f), point(5.f + i * 6.f, 16), kMenuAccent, 1);
		break;
	case EMenuIcon::kEdges:
		line(1, 15, 6, 15);
		line(6, 15, 6, 9);
		line(6, 9, 11, 9);
		line(11, 9, 11, 3);
		line(11, 3, 16, 3);
		break;
	case EMenuIcon::kLights:
		draw.AddCircle(point(8, 9), 4, kMenuAccent, 16, 1.5f);
		line(8, 1, 8, 3);
		line(8, 15, 8, 17);
		line(0, 9, 2, 9);
		line(14, 9, 16, 9);
		break;
	case EMenuIcon::kEnvironment:
		line(1, 15, 6, 5);
		line(6, 5, 12, 15);
		line(10, 11, 13, 8);
		line(13, 8, 17, 15);
		line(1, 15, 17, 15);
		break;
	case EMenuIcon::kModel:
		draw.AddCircle(point(8, 9), 7, kMenuAccent, 24, 1.5f);
		draw.AddCircleFilled(point(6, 6), 2, kMenuAccent);
		break;
	}
}


bool beginRenderOption(const char* label, EMenuIcon icon, const char* value = nullptr)
{
	auto* draw = ImGui::GetWindowDrawList();
	const auto pos = ImGui::GetCursorScreenPos();
	const float right = pos.x + ImGui::GetContentRegionAvail().x - 28;
	const auto color = ImGui::GetColorU32(ImGuiCol_TextDisabled);
	const float width = value ? ImGui::CalcTextSize(value).x : 0;
	const bool open = ImGui::BeginMenuEx(label, "    ");
	drawMenuIcon(*draw, pos, icon);
	if (value && right - width > pos.x + 155 * ImGui::GetIO().FontGlobalScale) draw->AddText({ right - width, pos.y }, color, value);
	return open;
}



bool beginCategory(const char* name, ImFont* font, bool enabled = true)
{
	const bool active = ImGui::IsPopupOpen(name);
	if (active) ImGui::PushStyleColor(ImGuiCol_Text, kMenuAccent);
	const float menu_width = std::min(310.f * ImGui::GetIO().FontGlobalScale, ImGui::GetMainViewport()->Size.x);
	ImGui::SetNextWindowSizeConstraints({ menu_width, 0 }, { FLT_MAX, FLT_MAX });
	const bool open = ImGui::BeginMenu(name, enabled);
	if (active) ImGui::PopStyleColor();
	if (open) ImGui::PushFont(render::ImGuiBackend::getFontForScale(font));
	return open;
}


void endCategory()
{
	ImGui::PopFont();
	ImGui::EndMenu();
}


void drawMenuMetrics(const PassMapFrameState& state, const std::string& scene, uint64_t frame_id)
{
	const float available = ImGui::GetContentRegionAvail().x;
	const float width = ImGui::GetWindowWidth();
	const float gap = 6.f;
	const float frame_width = ImGui::CalcTextSize("Frame: 00000000").x + 20;
	const float time_width = ImGui::CalcTextSize("CPU 000.00 ms").x + 22;
	const bool timings = available >= frame_width + 2 * time_width;
	const float status_width = timings ? frame_width + 2 * time_width : available >= frame_width ? frame_width : 0.f;
	const float right = width - status_width - 22;
	const float label_width = ImGui::CalcTextSize("Scene:").x + gap;
	if (!scene.empty() && right - ImGui::GetCursorPosX() > label_width + 48)
	{
		const float left = std::max(ImGui::GetCursorPosX() + 8, right - label_width - ImGui::CalcTextSize(scene.c_str()).x);
		ImGui::SetCursorPosX(left);
		ImGui::TextDisabled("Scene:");
		ImGui::SetCursorPosX(left + label_width);
		const auto pos = ImGui::GetCursorScreenPos();
		ImGui::PushClipRect(pos, { ImGui::GetWindowPos().x + right, pos.y + ImGui::GetFrameHeight() }, true);
		ImGui::TextUnformatted(scene.c_str());
		ImGui::PopClipRect();
		if (ImGui::GetItemRectSize().x > right - left - label_width) ImGui::SetItemTooltip("%s", scene.c_str());
	}
	if (!status_width) return;
	if (state.frozen) frame_id = state.frozen->graph.frame_id;
	double cpu_ms = -1;
	double gpu_ms = -1;
#ifdef BOREAL_PROFILING
	const auto read = [&](const PassMapFrameSnapshot& sample)
	{
		const auto& graph = sample.graph;
		if (!graph.gpu || !graph.gpu->tryRead() || !graph.recording.list_timings) return false;
		double first = INFINITY;
		double last = -INFINITY;
		unsigned queues = 0;
		bool calibrated = true;
		for (const auto& list : *graph.recording.list_timings)
		{
			if (list.milliseconds < 0) return false;
			first = std::min(first, list.begin_ms);
			last = std::max(last, list.begin_ms + list.milliseconds);
			calibrated &= list.calibrated;
			queues |= 1u << static_cast<unsigned>(list.queue);
		}
		if (!(last > first) || (!calibrated && (queues & (queues - 1)))) return false;

		frame_id = graph.frame_id;
		gpu_ms = last - first;
		if (sample.cpu && sample.cpu->number == frame_id)
			cpu_ms = std::chrono::duration<double, std::milli>(sample.cpu->end - sample.cpu->begin).count();
		return true;
	};
	if (state.frozen)
	{
		if (timings) read(*state.frozen);
	}
	else if (timings)
	{
		for (auto it = state.history.rbegin(); it != state.history.rend(); ++it)
			if (read(**it)) break;
	}
#endif
	ImGui::SetCursorPosX(width - status_width);
	ImGui::TextDisabled("Frame:");
	ImGui::SetCursorPosX(width - status_width + ImGui::CalcTextSize("Frame:").x + gap);
	ImGui::Text("%llu", static_cast<unsigned long long>(frame_id));
	if (!timings) return;
	ImGui::SetCursorPosX(width - 2 * time_width);
	if (cpu_ms >= 0) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kMenuMint), "CPU %.2f ms", cpu_ms);
	else ImGui::TextDisabled("CPU --");
	ImGui::SetCursorPosX(width - time_width);
	if (gpu_ms >= 0) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kMenuAccent), "GPU %.2f ms", gpu_ms);
	else ImGui::TextDisabled("GPU --");
}

}  // namespace



void DebugMenu::drawUiMenu()
{
	if (!beginCategory("UI", menu_item_font_)) return;
	ImGui::TextDisabled("Scale   %.0f%%", ImGui::GetIO().FontGlobalScale * 100.f);
	ImGui::Separator();
	if (ImGui::RadioButton("Auto", auto_scale_))
	{
		auto_scale_ = true;
		ImGui::MarkIniSettingsDirty();
	}
	ImGui::SetItemTooltip("Follow the output resolution. 100%% at 1080p, 200%% at 4K.");
	ImGui::SameLine();
	if (ImGui::RadioButton("Manual", !auto_scale_))
	{
		auto_scale_ = false;
		ImGui::MarkIniSettingsDirty();
	}
	ImGui::BeginDisabled(auto_scale_);
	ImGui::SetNextItemWidth(-FLT_MIN);
	if (ImGui::SliderInt("##ManualScale", &manual_scale_percent_, kMinimumScale, kMaximumScale, "%d%%", ImGuiSliderFlags_AlwaysClamp))
	{
		ImGui::MarkIniSettingsDirty();
	}
	ImGui::EndDisabled();
	ImGui::Separator();
	if (ImGui::MenuItem("Reset Layout...")) reset_request_ = EReset::kLayout;
	endCategory();
}


float DebugMenu::drawMenuBar(scene::Scene& scene, render::IRenderer& renderer, MenuRequest& request)
{
	const render::RenderSettings& render_settings = renderer.getRenderSettings();
	const auto& aa = render_settings.passes.postprocess.anti_aliasing;
	const char* aa_name = aa.fxaa ? "FXAA" : aa.taa ? "TAA" : "Off";
	const auto quality = getRenderQuality(render_settings.passes, { Pass::kGlobalIllumination, render_settings.ambient_occlusion, true });
	const char* quality_name = RenderQualityPreferences::kLabels[static_cast<size_t>(quality)];
	const char* lighting_name = render_settings.lighting_model == render::ELightingModel::kPBR ? "PBR" :
		render_settings.lighting_model == render::ELightingModel::kBlinnPhong ? "Blinn-Phong" : "Diffuse";

	ImGui::PushFont(render::ImGuiBackend::getFontForScale(menu_bar_font_));
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9, 8));
	const float logical_width = ImGui::GetMainViewport()->Size.x / ImGui::GetIO().FontGlobalScale;
	const bool compact = logical_width < 625.f;
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(compact ? 6.0f : 18.0f, 12));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 10));
	ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6);
	ImGui::PushStyleColor(ImGuiCol_MenuBarBg, IM_COL32(25, 35, 45, 255));
	ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(16, 22, 29, 255));
	ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(53, 70, 85, 255));
	ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(232, 242, 250, 255));
	ImGui::PushStyleColor(ImGuiCol_TextDisabled, kMenuMuted);
	ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(38, 63, 87, 255));
	ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32(42, 72, 99, 255));
	ImGui::PushStyleColor(ImGuiCol_HeaderActive, IM_COL32(48, 86, 118, 255));
	ImGui::PushStyleColor(ImGuiCol_CheckMark, kMenuMint);
	float menu_height = ImGui::GetFrameHeight();
	if (ImGui::BeginMainMenuBar())
	{
		menu_height = ImGui::GetWindowHeight();
		if (logical_width >= 520.f)
		{
			drawBorealMark();
			if (logical_width >= 725.f)
			{
				ImGui::SameLine(0.f, ImGui::GetFontSize() * .35f);
				ImGui::AlignTextToFramePadding();
				ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kMenuMint), "BOREAL");
			}
			ImGui::Separator();
		}

		// Keep the scale control reachable even when the selected scale exceeds the screen width.
		if (logical_width < 460.f) drawUiMenu();
		if (beginCategory("Scene", menu_item_font_, !active_scene_name_.empty() || !scene_names_.empty()))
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
			endCategory();
		}
		if (beginCategory("Render", menu_item_font_))
		{
			const auto graph_pos = ImGui::GetCursorScreenPos();
			pass_map_.drawMenuItem(kRenderGraphWindowName);
			drawMenuIcon(*ImGui::GetWindowDrawList(), graph_pos, EMenuIcon::kGraph);
			if (beginRenderOption("Passes", EMenuIcon::kPasses))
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
			const char* view_name = "Resource";
			if (renderer.getPassResourcePreview() == Resource::kNone)
			{
				for (const auto& view : render::kDebugRenderViews)
					if (view.mode == render_settings.debug_view) view_name = view.label;
			}
			if (beginRenderOption("Debug view", EMenuIcon::kView, view_name))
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
			ImGui::Separator();
			if (beginRenderOption("Render quality", EMenuIcon::kQuality, quality_name))
			{
				RenderPassSettings settings = renderer.getRenderSettings().passes;
				if (drawRenderQuality(settings, { Pass::kGlobalIllumination, render_settings.ambient_occlusion, true }, quality_preferences_))
				{
					renderer.setPassSettings(settings);
				}
				ImGui::EndMenu();
			}
			if (beginRenderOption("Anti-aliasing", EMenuIcon::kEdges, aa_name))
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
			ImGui::Separator();
			if (beginRenderOption("Lights", EMenuIcon::kLights))
			{
				directional_light_.drawMenuItem("Directional Light");
				point_lights_.drawMenuItem("Point lights");
				ImGui::EndMenu();
			}
			if (beginRenderOption("Environment", EMenuIcon::kEnvironment))
			{
				float intensity = scene.getDiffuseIblIntensity();
				if (ImGui::SliderFloat("Diffuse IBL intensity", &intensity, 0.0f, scene::kMaxDiffuseIblIntensity,
					"%.2f", ImGuiSliderFlags_AlwaysClamp))
				{
					scene.setDiffuseIblIntensity(intensity);
				}
				ImGui::EndMenu();
			}

			if (beginRenderOption("Lighting model", EMenuIcon::kModel, lighting_name))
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
			endCategory();
		}
		if (beginCategory("Engine", menu_item_font_))
		{
			profile_stats_.drawMenuItem("Profile Stats");
#ifdef BOREAL_PROFILING
			if (ImGui::MenuItem("Collect detailed timings", nullptr, &detailed_timings_enabled_)) ImGui::MarkIniSettingsDirty();
			ImGui::SetItemTooltip("Collect timing zones for Render Graph and pass profiles.");
#endif
			ImGui::Separator();
			if (ImGui::MenuItem("Pause when unfocused", nullptr, pause_on_focus_lost_))
			{
				pause_on_focus_lost_ = !pause_on_focus_lost_;
				ImGui::MarkIniSettingsDirty();
			}
			endCategory();
		}
		if (beginCategory("Tools", menu_item_font_))
		{
			request.reload_shaders = ImGui::MenuItem("Reload Shaders");
			ImGui::SetItemTooltip("Recompile shaders with changed source files or includes. Check Output for diagnostics.");
			ImGui::Separator();
			if (ImGui::MenuItem("Capture frame", nullptr, false, render_device_.hasFrameCapturer()))
			{
				render_device_.requestFrameCapture();
			}
			ImGui::Separator();
			if (ImGui::MenuItem("Reset All Settings...")) reset_request_ = EReset::kAll;
			endCategory();
		}
		if (logical_width >= 460.f) drawUiMenu();
		ImGui::PushFont(render::ImGuiBackend::getFontForScale(graph_fonts_.emphasis));
		ImGui::AlignTextToFramePadding();
		drawMenuMetrics(pass_map_frame_, active_scene_name_, renderer.getPassMapFrameGraph().frame_id);
		ImGui::PopFont();
		ImGui::EndMainMenuBar();
	}
	ImGui::PopStyleVar(4);
	ImGui::PopFont();
	ImGui::PopStyleColor(9);
	return menu_height;
}

}  // namespace engine
