#include "debugmenu.h"
#include "debug/graphinspection.hpp"
#include "debug/passcontrols.hpp"
#include "debug/passprofile.hpp"
#include "debug/passsettings.hpp"
#include "debug/widgets.hpp"
#include <engine/about.h>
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
	const auto settings = restoreRenderOptions(initial_settings_, render_options_, quality_preferences_);
	if (settings.ambient_occlusion != initial_settings_.ambient_occlusion) renderer.setAmbientOcclusion(settings.ambient_occlusion);
	if (settings.taa_implementation != initial_settings_.taa_implementation) renderer.setTaaImplementation(settings.taa_implementation);
	if (settings.lighting_model != initial_settings_.lighting_model) renderer.setLightingModel(settings.lighting_model);
	renderer.setPassSettings(settings.passes);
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
	return visible_ || target_viewer_ || directional_light_.isVisible(false) || point_lights_.isVisible(false) ||
		profile_stats_.isVisible(false) || pass_map_.isVisible(false) || ray_tracing_.isVisible(false) ||
		std::any_of(pass_windows_.begin(), pass_windows_.end(), [](const WindowState& window) { return window.isVisible(false); });
}


void DebugMenu::toggle()
{
	if (reset_request_ != EReset::kNone || about_visible_) return;
	visible_ = !visible_;
	if (!hasVisibleInterface()) clearTimingHistory();
}


void DebugMenu::clearTimingHistory()
{
	pass_map_frame_.history.clear();
#ifdef BOREAL_PROFILING
	ray_tracing_.frames.clear();
#endif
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
	drawTargetViewer(renderer, menu_height);
	drawRayTracing(scene, renderer);
	drawLightControls(scene);
#ifdef BOREAL_PROFILING
	const bool detailed = detailed_timings_enabled_;
#else
	const bool detailed = false;
#endif
	drawPassMap(renderer, scene, quality_preferences_, pass_map_, pass_windows_, visible_, detailed,
		pass_map_frame_, pass_map_navigation_, graph_fonts_);
	// A pass can be turned off from several windows while its isolated output is still selected.
	const auto view = render_settings.debug_view;
	if (renderer.getPassResourcePreview() == render::EPassMapResource::kNone &&
		unavailableView(view, render_settings.passes.indirect_diffuse) && !unavailableView(view, previous.passes.indirect_diffuse))
	{
		renderer.setDebugView(render::EDebugRenderView::kFinal);
	}
	if (quality_preferences_.discardOverrides(render_settings.passes, render_settings.ambient_occlusion))
	{
		ImGui::MarkIniSettingsDirty();
	}
	if (!resetting && rememberRenderOptions(render_options_, renderer.getRenderSettings(), previous))
	{
		ImGui::MarkIniSettingsDirty();
	}
	drawProfileStats(renderer, menu_height);
	if (!hasVisibleInterface()) clearTimingHistory();
	return request;
}


#ifdef BOREAL_PROFILING
bool DebugMenu::hasVisiblePassProfile() const
{
	if (ray_tracing_.isVisible(visible_)) return true;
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


enum class EMenuIcon { kGraph, kRayTracing, kPasses, kView, kQuality, kEdges, kLights, kEnvironment, kModel };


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
	case EMenuIcon::kRayTracing:
		line(1, 4, 8, 14);
		line(8, 14, 16, 2);
		line(1, 15, 16, 15);
		draw.AddCircleFilled(point(8, 14), 2.4f, kMenuAccent);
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


using View = render::EDebugRenderView;

struct FramePreview
{
	const char* label;
	Resource resource;
};

static constexpr FramePreview kFramePreviews[] = {
	{ "Point Shadow Map (First Light)", Resource::kPointShadowDepth },
	{ "SSGI Source", Resource::kSsgiSource },
	{ "Specular IBL", Resource::kSpecularIbl },
	{ "Specular Response", Resource::kSpecularResponse },
	{ "Software Specular Radiance", Resource::kSoftwareSpecular },
	{ "TAA Color", Resource::kTemporalColor },
	{ "Auto Exposure", Resource::kAutoExposure },
};


static const char* debugViewName(const render::IRenderer& renderer)
{
	const auto resource = renderer.getPassResourcePreview();
	if (resource == Resource::kNone)
	{
		for (const auto& view : render::kDebugRenderViews)
			if (view.mode == renderer.getRenderSettings().debug_view) return view.label;
	}
	for (const auto& item : renderer.getTargetPreviews())
		if (item.resource == resource) return item.label;
	if (resource == Resource::kDiffuseSkyIrradiance) return "Diffuse Sky HDR";
	for (const auto& item : kFramePreviews)
		if (item.resource == resource) return item.label;
	return "Frame Resource";
}


const char* unavailableView(View view, const render::IndirectDiffuseSettings& diffuse)
{
	switch (view)
	{
	case View::kDiffuseSkyRaw:
	case View::kDiffuseSkyHdr: return diffuse.sky_visibility ? nullptr : "Diffuse Sky HDR";
	case View::kSoftwareGiRaw: return diffuse.enabled && diffuse.software_gi ? nullptr : "Software GI";
	case View::kSsgiRaw: return diffuse.enabled && diffuse.ssgi ? nullptr : "SSGI";
	case View::kSoftwareGiSkyBounce:
	case View::kIndirectOnly: return diffuse.enabled ? nullptr : "Indirect Diffuse";
	default: return nullptr;
	}
}


static void stepDebugView(render::IRenderer& renderer, bool forward)
{
	const auto& settings = renderer.getRenderSettings();
	const auto& views = render::kDebugRenderViews;
	constexpr size_t count = std::size(render::kDebugRenderViews);
	size_t index = 0;
	for (size_t i = 0; i < count; ++i)
		if (views[i].mode == settings.debug_view) index = i;

	// Frame resources depend on the previous frame. Only cycle stable view IDs.
	for (size_t i = 0; i < count; ++i)
	{
		index = (index + (forward ? 1 : count - 1)) % count;
		if (!unavailableView(views[index].mode, settings.passes.indirect_diffuse))
		{
			renderer.setDebugView(views[index].mode);
			break;
		}
	}
}


static void drawTargetLabel(const render::IRenderer& renderer, float top, float left = 0.f)
{
	if (renderer.getRenderSettings().debug_view == View::kFinal && renderer.getPassResourcePreview() == Resource::kNone) return;
	std::string caption = debugViewName(renderer);
	for (const auto& item : renderer.getTargetPreviews())
	{
		if (item.resource == renderer.getPassResourcePreview())
		{
			caption += " (" + item.name + ")";
			break;
		}
	}
	const char* label = caption.c_str();
	const auto origin = ImGui::GetMainViewport()->Pos;
	const float pad = ImGui::GetFontSize() * 0.45f;
	const ImVec2 pos{ origin.x + left + pad, origin.y + top + pad };
	const auto size = ImGui::CalcTextSize(label);
	auto* draw = ImGui::GetBackgroundDrawList();
	draw->AddRectFilled(pos, { pos.x + size.x + 2 * pad, pos.y + size.y + 2 * pad }, IM_COL32(14, 23, 32, 230), 4.f);
	draw->AddText({ pos.x + pad, pos.y + pad }, kMenuMint, label);
}


void DebugMenu::updateDebugView(render::IRenderer& renderer)
{
	const auto& io = ImGui::GetIO();
	if (!io.WantTextInput && io.KeyMods == ImGuiMod_None && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
	{
		if (ImGui::IsKeyPressed(ImGuiKey_F4, false)) renderer.setDebugView(View::kFinal);
		else if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) stepDebugView(renderer, false);
		else if (ImGui::IsKeyPressed(ImGuiKey_F3, false)) stepDebugView(renderer, true);
	}
	renderer.setTargetViewerEnabled(target_viewer_);
	if (!target_viewer_) renderer.inspectPixel(std::nullopt);
	if (!hasVisibleInterface()) drawTargetLabel(renderer, 0.f);
}


static void drawDebugViews(render::IRenderer& renderer)
{
	const auto& settings = renderer.getRenderSettings();
	const auto preview = renderer.getPassResourcePreview();
	const auto draw = [&](const render::DebugRenderViewEntry& view)
	{
		const bool selected = settings.debug_view == view.mode && preview == Resource::kNone;
		const char* missing = unavailableView(view.mode, settings.passes.indirect_diffuse);
		if (ImGui::MenuItem(view.label, nullptr, selected, !missing)) renderer.setDebugView(view.mode);
		if (selected) ImGui::SetItemDefaultFocus();
		if (missing && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("Enable %s to inspect this signal.", missing);
		else if (view.hint) ImGui::SetItemTooltip("%s", view.hint);
	};

	for (const auto& view : render::kDebugRenderViews)
	{
		if (view.section) ImGui::SeparatorText(view.section);
		draw(view);
	}

	ImGui::SeparatorText("Frame Resources");
	const auto& resources = renderer.getPassMapResourceInfos();
	for (const auto& [label, resource] : kFramePreviews)
	{
		const bool available = resources[static_cast<size_t>(resource)].isTexture();
		if (ImGui::MenuItem(label, nullptr, preview == resource, available))
			renderer.setPassResourcePreview(resource);
		if (preview == resource) ImGui::SetItemDefaultFocus();
		if (!available && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("Not produced in this frame. Check Final and the source pass.");
	}
}


static void drawPixelInspector(render::IRenderer& renderer, bool enabled, float top)
{
	const auto* viewport = ImGui::GetMainViewport();
	const ImVec2 mouse = ImGui::GetMousePos();
	const float x = mouse.x - viewport->Pos.x;
	const float y = mouse.y - viewport->Pos.y;
	const auto size = viewport->Size;
	if (!enabled || ImGui::GetIO().WantCaptureMouse || x < 0 || y < top || x >= size.x || y >= size.y)
	{
		renderer.inspectPixel(std::nullopt);
		return;
	}

	const math::Vector2 cursor{ (std::floor(x) + 0.5f) / size.x, (std::floor(y) + 0.5f) / size.y };
	renderer.inspectPixel(cursor);
	const auto& sample = renderer.getPixelSample();
	if (!sample || sample->resource != renderer.getPassResourcePreview() ||
		sample->view != renderer.getRenderSettings().debug_view) return;

	// Never label an older asynchronous sample as the texel now under the mouse.
	const bool output = sample->resource == Resource::kNone;
	const bool cube = sample->face >= 0;
	const uint32_t width = sample->width * (cube ? 3 : 1);
	const uint32_t height = sample->height * (cube ? 2 : 1);
	const float scale = output ? 1.f : (width * size.y) / (height * size.x);
	const float u = (cursor.x - 0.5f) / (std::min)(scale, 1.f) + 0.5f;
	const float v = (cursor.y - 0.5f) / (std::min)(1.f / scale, 1.f) + 0.5f;
	if (u < 0 || v < 0 || u >= 1 || v >= 1) return;
	const auto tx = static_cast<uint32_t>(u * width);
	const auto ty = static_cast<uint32_t>(v * height);
	if (tx % sample->width != sample->x || ty % sample->height != sample->y ||
		(cube && static_cast<int>(3 * (ty / sample->height) + tx / sample->width) != sample->face)) return;

	if (ImGui::BeginTooltip())
	{
		ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kMenuMint), "%s", debugViewName(renderer));
		ImGui::TextDisabled("%s   %u x %u", output ? "Display" : "Source", sample->width, sample->height);
		ImGui::Text("X %u   Y %u", sample->x, sample->y);
		if (cube) ImGui::Text("Face %d", sample->face);
		ImGui::Separator();
		const auto& color = sample->rgba;
		if (sample->resource == Resource::kDepth || sample->resource == Resource::kPointShadowDepth)
			ImGui::Text("Depth  %.8f", color[0]);
		else if (sample->resource == Resource::kShadowVisibility || sample->resource == Resource::kSsao)
			ImGui::Text("Visibility  %.6f", color[0]);
		else
		{
			ImGui::Text("R  %.6f    G  %.6f", color[0], color[1]);
			ImGui::Text("B  %.6f    A  %.6f", color[2], color[3]);
		}
		ImGui::EndTooltip();
	}
}


void DebugMenu::drawTargetViewer(render::IRenderer& renderer, float top)
{
	renderer.setTargetViewerEnabled(target_viewer_);
	if (!target_viewer_)
	{
		drawTargetLabel(renderer, top);
		return;
	}

	const auto* viewport = ImGui::GetMainViewport();
	const float em = ImGui::GetFontSize();
	const float margin = em * 0.6f;
	const float width = (std::min)(em * 13.f, viewport->Size.x * 0.42f);
	const float height = (std::max)(1.f, viewport->Size.y - top - 2 * margin);
	ImGui::SetNextWindowPos({ viewport->Pos.x + margin, viewport->Pos.y + top + margin });
	ImGui::SetNextWindowSize({ width, height });
	ImGui::SetNextWindowBgAlpha(0.95f);
	constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;
	if (ImGui::Begin("##TargetViewer", nullptr, flags))
	{
		ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kMenuMint), "Render Targets");
		ImGui::SameLine();
		ImGui::SetCursorPosX(ImGui::GetWindowWidth() - ImGui::GetFrameHeight() - ImGui::GetStyle().WindowPadding.x);
		if (ImGui::SmallButton("X"))
		{
			target_viewer_ = false;
			renderer.setTargetViewerEnabled(false);
			renderer.setDebugView(View::kFinal);
		}
		ImGui::SetItemTooltip("Close and return to Final");
		ImGui::Checkbox("Pixel Inspector", &pixel_inspector_);
		if (ImGui::Button("Final   F4")) renderer.setDebugView(View::kFinal);
		ImGui::SameLine();
		ImGui::SetNextItemWidth(-1.f);
		if (ImGui::BeginCombo("##Signals", "Views", ImGuiComboFlags_HeightLarge))
		{
			drawDebugViews(renderer);
			ImGui::EndCombo();
		}
		ImGui::Separator();
		if (target_viewer_ && ImGui::BeginChild("##Thumbnails"))
		{
			if (renderer.getTargetPreviews().empty()) ImGui::TextDisabled("Preparing previews...");
			for (const auto& item : renderer.getTargetPreviews())
			{
				const bool active = renderer.getPassResourcePreview() == item.resource;
				const float w = (std::max)(1.f, ImGui::GetContentRegionAvail().x);
				const float h = w * 9.f / 16.f;
				const float inset = em * 0.35f;
				const float wrap = (std::max)(1.f, w - 2.f * inset);
				const std::string name = "(" + item.name + ")";
				const float name_height = ImGui::CalcTextSize(name.c_str(), nullptr, false, wrap).y;
				const auto pos = ImGui::GetCursorScreenPos();
				if (ImGui::InvisibleButton(item.label, { w, h + em * 1.6f + name_height }))
					renderer.setPassResourcePreview(item.resource);
				if (!ImGui::IsItemVisible()) continue;
				const bool hover = ImGui::IsItemHovered();
				auto* draw = ImGui::GetWindowDrawList();
				const auto end = ImGui::GetItemRectMax();
				draw->AddRectFilled(pos, end, active ? IM_COL32(25, 73, 74, 255) : IM_COL32(30, 43, 55, 255), 4.f);
				draw->AddImage(reinterpret_cast<ImTextureID>(item.image), pos, { end.x, pos.y + h });
				if (active || hover) draw->AddRect(pos, end, active ? kMenuMint : IM_COL32(135, 173, 198, 255), 4.f);
				draw->AddText({ pos.x + inset, pos.y + h + em * 0.25f },
					active ? kMenuMint : ImGui::GetColorU32(ImGuiCol_Text), item.label);
				draw->AddText(ImGui::GetFont(), em, { pos.x + inset, pos.y + h + em * 1.3f },
					IM_COL32(169, 191, 207, 255), name.c_str(), nullptr, wrap);
				if (hover) ImGui::SetTooltip("%s (%s)", item.label, item.name.c_str());
			}
		}
		if (target_viewer_) ImGui::EndChild();
	}
	ImGui::End();
	drawTargetLabel(renderer, top, margin + width);
	drawPixelInspector(renderer, target_viewer_ && pixel_inspector_, top);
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
	bool open_about = false;
	if (ImGui::BeginMainMenuBar())
	{
		menu_height = ImGui::GetWindowHeight();
		if (logical_width >= 520.f)
		{
			drawBorealMark(std::round(ImGui::GetFontSize() * 1.18f));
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
			const auto ray_pos = ImGui::GetCursorScreenPos();
			ray_tracing_.drawMenuItem(kRayTracingWindowName);
			drawMenuIcon(*ImGui::GetWindowDrawList(), ray_pos, EMenuIcon::kRayTracing);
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
			if (beginRenderOption("Denoisers", EMenuIcon::kEdges))
			{
				drawDenoisers(renderer);
				ImGui::EndMenu();
			}
			const auto targets_pos = ImGui::GetCursorScreenPos();
			if (ImGui::MenuItemEx("Render Targets", "    ", nullptr, target_viewer_))
			{
				target_viewer_ = !target_viewer_;
				if (!target_viewer_) renderer.setDebugView(View::kFinal);
			}
			drawMenuIcon(*ImGui::GetWindowDrawList(), targets_pos, EMenuIcon::kView);
			ImGui::Separator();
			if (beginRenderOption("Render quality", EMenuIcon::kQuality, quality_name))
			{
				RenderPassSettings settings = renderer.getRenderSettings().passes;
				const RenderQualityScope scope{ Pass::kGlobalIllumination, render_settings.ambient_occlusion, true };
				if (drawRenderQuality(renderer, settings, scope, quality_preferences_))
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
				drawSkyIntensity(scene);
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
			ImGui::Separator();
			open_about = ImGui::MenuItem("About Boreal Engine");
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
	about_visible_ = drawAboutDialog(open_about);
	return menu_height;
}

}  // namespace engine
