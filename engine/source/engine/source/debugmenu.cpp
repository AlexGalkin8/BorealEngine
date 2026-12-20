#include "debugmenu.h"

#include <engine/core/utility/debugstats.h>
#include <engine/core/utility/utility.h>
#include <engine/render/debug/viewportguides.h>
#include <engine/render/imguibackend.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")


namespace engine {

static constexpr double kBytesPerMiB = 1024.0 * 1024.0;
static constexpr double kBytesPerGiB = 1024.0 * kBytesPerMiB;
static constexpr float kTimingBarMinScaleMs = 5.0f;
static constexpr float kTimingScaleHeadroom = 1.25f;
static constexpr float kDebugMenuFontSize = 13.0f;
static constexpr float kProfileStatsFontSize = 16.0f;
static constexpr float kPassMapTitleFontSize = 15.0f;
static constexpr ImVec4 kNormalMetricColor(0.53f, 0.84f, 0.74f, 1.0f);
static constexpr ImVec4 kElevatedMetricColor(0.99f, 0.75f, 0.38f, 1.0f);
static constexpr ImVec4 kCriticalMetricColor(0.97f, 0.49f, 0.42f, 1.0f);
static constexpr ImVec4 kPassMapLowGpuLoadColor(0.40f, 0.67f, 0.98f, 1.0f);
static constexpr char kDebugLayoutSettingsType[] = "BorealDebug";
static constexpr char kProfileModeSettingsName[] = "Profile Stats Mode";
static constexpr char kPassMapSettingsName[] = "Pass Map View";
static constexpr float kPassMapMinimumZoom = 0.08f;
static constexpr float kPassMapMaximumZoom = 2.5f;
static constexpr std::string_view kPassMapTabNames[] = { "Frame", "Postprocess" };
static constexpr std::string_view kPassMapStatusNames[] = { "All", "Executed", "Skipped" };
static constexpr std::string_view kPassMapDependencyNames[] = { "Both", "Upstream", "Downstream" };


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


static void readPassMapCanvasSettings(std::string_view text, PassMapCanvasView& view)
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
	const auto read_option = [value](auto& option, const auto& names)
	{
		const auto found = std::ranges::find(names, value);
		if (found != std::end(names))
		{
			option = static_cast<std::remove_reference_t<decltype(option)>>(found - std::begin(names));
		}
	};
	if (key == "ActiveTab")
	{
		read_option(navigation.active_tab, kPassMapTabNames);
		navigation.requested_tab = navigation.active_tab;
	}
	else if (key == "FrameCanvas")
	{
		readPassMapCanvasSettings(value, navigation.getView(EPassMapTab::kFrame));
	}
	else if (key == "PostprocessCanvas")
	{
		readPassMapCanvasSettings(value, navigation.getView(EPassMapTab::kPostprocess));
	}
	else if (key == "StatusFilter")
	{
		read_option(navigation.status_filter, kPassMapStatusNames);
	}
	else if (key == "DependencyDirection")
	{
		read_option(navigation.dependency_mode, kPassMapDependencyNames);
	}
	else if (key == "GiExpanded")
	{
		navigation.gi_expanded = value == "1";
	}
	else if ((key == "ColorGpuLoad" || key == "HighlightGpuTop") && (value == "0" || value == "1"))
	{
		navigation.color_gpu_load = value == "1";
	}
}


static void writePassMapSettings(const PassMapNavigation& navigation, ImGuiTextBuffer& output)
{
	const PassMapCanvasView& frame = navigation.views[static_cast<size_t>(EPassMapTab::kFrame)];
	const PassMapCanvasView& postprocess = navigation.views[static_cast<size_t>(EPassMapTab::kPostprocess)];
	const std::string settings = std::format(
		"[{}][{}]\nActiveTab={}\nFrameCanvas={} {} {}\nPostprocessCanvas={} {} {}\nStatusFilter={}\n"
		"DependencyDirection={}\nColorGpuLoad={}\nGiExpanded={}\n\n",
		kDebugLayoutSettingsType, kPassMapSettingsName, kPassMapTabNames[static_cast<size_t>(navigation.active_tab)],
		frame.zoom, frame.offset_x, frame.offset_y, postprocess.zoom, postprocess.offset_x, postprocess.offset_y,
		kPassMapStatusNames[static_cast<size_t>(navigation.status_filter)],
		kPassMapDependencyNames[static_cast<size_t>(navigation.dependency_mode)], navigation.color_gpu_load ? 1 : 0, navigation.gi_expanded ? 1 : 0);
	output.append(settings.data(), settings.data() + settings.size());
}


static bool drawProfileButton(const char* label, bool active = false)
{
	constexpr ImVec4 kButtonBackgroundColor(0.62f, 0.72f, 0.77f, 0.06f);
	constexpr ImVec4 kButtonBorderColor(0.62f, 0.72f, 0.77f, 0.60f);
	constexpr ImVec4 kButtonActiveBorderColor(0.53f, 0.84f, 0.74f, 0.85f);
	constexpr ImVec4 kButtonHoverColor(0.53f, 0.84f, 0.74f, 0.16f);
	constexpr ImVec4 kButtonPressedColor(0.53f, 0.84f, 0.74f, 0.26f);
	ImGui::PushStyleColor(ImGuiCol_Button, kButtonBackgroundColor);
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kButtonHoverColor);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, kButtonPressedColor);
	ImGui::PushStyleColor(ImGuiCol_Border, active ? kButtonActiveBorderColor : kButtonBorderColor);
	ImGui::PushStyleColor(ImGuiCol_Text, active ? kNormalMetricColor : ImGui::GetStyleColorVec4(ImGuiCol_Text));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
	const bool pressed = ImGui::SmallButton(label);
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(5);
	return pressed;
}


static void drawWindowPin(bool& pinned)
{
	ImGuiWindow& window = *ImGui::GetCurrentWindow();
	const ImGuiStyle& style = ImGui::GetStyle();
	const float font_size = ImGui::GetFontSize();
	const ImRect title_bar = window.TitleBarRect();
	const float controls_right = title_bar.Max.x - style.FramePadding.x;
	const float control_spacing = font_size + style.ItemInnerSpacing.x;
	float button_right = controls_right - (window.HasCloseButton ? control_spacing : 0.0f);
	if (!(window.Flags & ImGuiWindowFlags_NoCollapse) && style.WindowMenuButtonPosition == ImGuiDir_Right)
	{
		button_right -= control_spacing;
	}

	constexpr char kLabel[] = "Pin";
	const ImVec2 text_size = ImGui::CalcTextSize(kLabel);
	const float button_left = button_right - text_size.x - 2.0f * style.FramePadding.x;
	const float button_top = title_bar.Min.y + style.FramePadding.y;
	const ImRect button(ImVec2(button_left, button_top), ImVec2(button_right, button_top + font_size));
	if (button_left < title_bar.Min.x + control_spacing + style.FramePadding.x)
	{
		return;
	}

	// ImGui normally clips widgets to the window body after Begin().
	ImRect clip = title_bar;
	clip.ClipWith(window.OuterRectClipped);
	ImGui::PushClipRect(clip.Min, clip.Max, false);
	const ImGuiNavLayer previous_layer = window.DC.NavLayerCurrent;
	window.DC.NavLayerCurrent = ImGuiNavLayer_Menu;
	const ImGuiID id = window.GetID("##DebugWindowPin");
	if (ImGui::ItemAdd(button, id, nullptr, ImGuiItemFlags_NoNavDefaultFocus))
	{
		bool hovered = false;
		bool held = false;
		if (ImGui::ButtonBehavior(button, id, &hovered, &held))
		{
			pinned = !pinned;
			ImGui::MarkIniSettingsDirty();
		}
		const ImGuiCol background = pinned || (held && hovered) ? ImGuiCol_ButtonActive : hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button;
		window.DrawList->AddRectFilled(button.Min, button.Max, ImGui::GetColorU32(background), style.FrameRounding);
		ImGui::RenderNavCursor(button, id, ImGuiNavRenderCursorFlags_Compact);
		const ImVec2 text(button_left + style.FramePadding.x, button_top + (font_size - text_size.y) * 0.5f);
		window.DrawList->AddText(text, ImGui::GetColorU32(ImGuiCol_Text), kLabel);
		ImGui::SetItemTooltip("%s", pinned ? "Unpin this window" : "Keep this window visible when the debug menu is closed");
	}
	window.DC.NavLayerCurrent = previous_layer;
	ImGui::PopClipRect();
}


class DebugWindowTitleStyle final : public utility::NonCopyable
{
public:
	DebugWindowTitleStyle()
	{
		ImGui::PushStyleColor(ImGuiCol_TitleBg, ImVec4(0.10f, 0.12f, 0.13f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ImVec4(0.15f, 0.17f, 0.18f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_TitleBgCollapsed, ImVec4(0.10f, 0.12f, 0.13f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.34f, 0.40f, 0.43f, 0.75f));
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.72f, 0.77f, 0.12f));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.62f, 0.72f, 0.77f, 0.24f));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.53f, 0.84f, 0.74f, 0.42f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);  // ImGui draws the title separator with the frame border.
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
	}

	~DebugWindowTitleStyle()
	{
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor(7);
	}
};


static bool beginPinnableWindow(const char* name, bool& open, bool& pinned, ImGuiWindowFlags flags = 0)
{
	if (flags & ImGuiWindowFlags_NoTitleBar)
	{
		return ImGui::Begin(name, &open, flags);
	}

	const DebugWindowTitleStyle title_style;
	const bool draw_contents = ImGui::Begin(name, &open, flags);
	if (!open)
	{
		ImGui::MarkIniSettingsDirty();
	}
	if (open && !ImGui::GetCurrentWindow()->Hidden)
	{
		drawWindowPin(pinned);
	}
	return draw_contents;
}


void DebugMenu::WindowState::drawMenuItem(const char* label)
{
	if (ImGui::MenuItem(label, nullptr, &open))
	{
		ImGui::MarkIniSettingsDirty();
	}
	pinned &= open;
}


class DebugMenu::Statistics
{
public:
	explicit Statistics(uint64_t adapter_id)
		: gpu_instance_prefix_(std::format(L"pid_{}_luid_0x{:08x}_0x{:08x}_",
			GetCurrentProcessId(), static_cast<uint32_t>(adapter_id >> 32), static_cast<uint32_t>(adapter_id)))
	{}

	void recordFrameInterval(float milliseconds, core::TimingStatistics::Clock::time_point now)
	{
		// Consume the preceding interval even if its iteration skipped rendering.
		const bool has_cpu_times = std::exchange(cpu_times_pending_, false);
		if (!std::isfinite(milliseconds) || milliseconds <= 0.0f)
		{
			pending_frame_events_.clear();
			return;
		}
		if (!has_cpu_times && pending_frame_events_.empty())
		{
			return;
		}

		const int64_t time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
		latest_frame_bucket_ = time_ms / kFrameHistoryBucketMs;
		if (has_cpu_times)
		{
			frame_times_.add(milliseconds, now);
			discardExpiredFrameIntervals(now);
			frame_intervals_.push_back({ now, milliseconds });
			FrameHistoryBucket& bucket = frame_history_[static_cast<size_t>(latest_frame_bucket_ % kFrameHistoryBucketCount)];
			if (bucket.index != latest_frame_bucket_ || milliseconds > bucket.worst_ms)
			{
				bucket = { latest_frame_bucket_, frame_count_, milliseconds, pending_cpu_times_ };
			}
		}
		for (FrameEvent& event : pending_frame_events_)
		{
			event.bucket_index = latest_frame_bucket_;
			event.frame_number = has_cpu_times ? frame_count_ : 0;
			frame_events_.push_back(std::move(event));
		}
		pending_frame_events_.clear();
		while (!frame_events_.empty() && frame_events_.front().bucket_index <= latest_frame_bucket_ - kFrameHistoryBucketCount)
		{
			frame_events_.pop_front();
		}
	}

	void discardPendingFrameTiming()
	{
		cpu_times_pending_ = false;
		pending_frame_events_.clear();
	}

	void recordFrameEvent(EFrameEvent type, std::string_view detail)
	{
		pending_frame_events_.push_back({ type, std::string(detail) });
	}

	void recordCpuTimes(const CpuFrameTimes& times)
	{
		const core::TimingStatistics::Clock::time_point now = core::TimingStatistics::Clock::now();
		cpu_frame_times_.add(times.before_present_ms, now);
		cpu_update_times_.add(times.update_ms, now);
		cpu_render_times_.add(times.render_ms, now);
		cpu_ui_times_.add(times.ui_ms, now);
		cpu_present_times_.add(times.present_ms, now);
		pending_cpu_times_ = times;
		cpu_times_pending_ = true;
		++frame_count_;
	}

	bool isAdvanced() const { return advanced_; }
	void setAdvanced(bool advanced) { advanced_ = advanced; }

	ImGuiWindowFlags prepareWindow()
	{
		if (!advanced_)
		{
			ImGui::SetNextWindowSize(ImVec2(460.0f, 0.0f), ImGuiCond_Always);
			return ImGuiWindowFlags_AlwaysAutoResize;
		}
		ImGui::SetNextWindowSize(advanced_size_, restore_advanced_size_ ? ImGuiCond_Always : ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSizeConstraints(ImVec2(550.0f, 310.0f), ImVec2(FLT_MAX, FLT_MAX));
		restore_advanced_size_ = false;
		return ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	}

	void update(render::IRenderDevice& render_device)
	{
		const uint64_t now_ms = GetTickCount64();
		if (now_ms - last_sample_ms_ >= 500)
		{
			sample(render_device, now_ms);
		}
	}

	static void drawFrameSummary(const char* label, float frame_ms)
	{
		const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
		const float fps = frame_ms > 0.0f ? std::round(1000.0f / frame_ms) : 0.0f;
		const ImVec4 color = frame_ms > 0.0f ? getFrameRateColor(fps) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
		ImGui::TextUnformatted(label);
		ImGui::SameLine();
		ImGui::TextColored(color, "%.1f ms", frame_ms);
		const std::string fps_label = frame_ms > 0.0f ? std::format("{:.0f} FPS", fps) : "-- FPS";
		ImGui::SameLine(right - ImGui::CalcTextSize(fps_label.c_str()).x);
		ImGui::TextColored(color, "%s", fps_label.c_str());
		if (frame_ms > 0.0f)
		{
			ImGui::SetItemTooltip("Up to 30 FPS is red, 31 to 89 FPS is orange, and 90 FPS or higher is teal.");
		}
	}

	void drawSimple(render::IRenderDevice& render_device)
	{
		const float start = ImGui::GetCursorPosX();
		const float width = ImGui::GetContentRegionAvail().x;
		const float label_width = ImGui::CalcTextSize("GPU  000.0 ms").x + ImGui::GetStyle().ItemSpacing.x;
		drawFrameSummary("Frame", frame_times_.getAverage());
		drawFrameHistory();
		ImGui::Separator();

		const float cpu_ms = cpu_frame_times_.getAverage();
		const float gpu_ms = static_cast<float>(*std::max_element(gpu_work_ms_.begin(), gpu_work_ms_.end()));
		const float bar_scale_ms = (std::max)(kTimingBarMinScaleMs, (std::max)(cpu_ms, gpu_ms) * kTimingScaleHeadroom);
		drawTimingBar("CPU", cpu_ms, bar_scale_ms, start + label_width, "Average CPU frame time before Present. This can include waits.");
		drawTimingBar("GPU", gpu_ms, bar_scale_ms, start + label_width, "Average timed work per frame on the busiest D3D12 queue.");
		ImGui::Separator();

		drawUsage("CPU", cpu_usage_, 0);
		ImGui::SameLine();
		drawUsage("GPU", gpu_usage_ >= 0.0 ? gpu_usage_ : gpu_busy_estimate_, 0, gpu_usage_ < 0.0);
		if (gpu_usage_ < 0.0 && gpu_busy_estimate_ >= 0.0)
		{
			ImGui::SetItemTooltip("GPU usage is estimated from D3D12 queue timings.");
		}
		const ImGuiStyle& style = ImGui::GetStyle();
		const char* memory_label = simple_memory_open_ ? "v Memory" : "> Memory";
		const float button_padding = 4.0f * style.FramePadding.x + style.ItemSpacing.x;
		const float controls_width = ImGui::CalcTextSize(memory_label).x + ImGui::CalcTextSize("Advanced").x + button_padding;
		ImGui::SameLine(start + width - controls_width);
		if (drawProfileButton(memory_label, simple_memory_open_))
		{
			simple_memory_open_ = !simple_memory_open_;
		}
		ImGui::SameLine();
		drawModeButton();
		if (simple_memory_open_)
		{
			drawSimpleMemory(render_device);
		}
	}

	void drawAdvancedSummary(uint32_t width, uint32_t height)
	{
		advanced_size_ = ImGui::GetWindowSize();
		const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
		ImGui::TextDisabled("Back buffer  %u x %u", width, height);
		ImGui::SameLine(right - ImGui::CalcTextSize("Simple").x - 2.0f * ImGui::GetStyle().FramePadding.x);
		drawModeButton();

		constexpr ImGuiTableFlags kSummaryFlags = ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX;
		ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(10.0f, 7.0f));
		if (ImGui::BeginTable("Performance summary", 3, kSummaryFlags))
		{
			ImGui::TableNextRow();
			ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_FrameBg, 0.55f));

			ImGui::TableNextColumn();
			ImGui::TextDisabled("FRAME");
			const float latest_ms = frame_times_.getLatest();
			if (latest_ms > 0.0f)
			{
				ImGui::TextColored(getFrameTimeColor(latest_ms), "%.0f FPS", 1000.0f / latest_ms);
				ImGui::SameLine();
				ImGui::Text("%.2f ms", latest_ms);
			}
			else
			{
				ImGui::TextDisabled("-- FPS");
			}
			ImGui::SetItemTooltip("Latest frame interval, including time spent in Present.");
			const float average_ms = frame_times_.getAverage();
			if (average_ms > 0.0f)
			{
				ImGui::TextDisabled("Avg  %.2f ms", average_ms);
				ImGui::SetItemTooltip("Smoothed frame interval: %.0f FPS.", 1000.0f / average_ms);
			}

			ImGui::TableNextColumn();
			ImGui::TextDisabled("CPU");
			drawAverageTime(cpu_frame_times_.getAverage(), "avg main", "Average main-thread frame time before Present, including waits.");
			drawUsage("Process load", cpu_usage_);
			ImGui::SetItemTooltip("CPU time used by Showcase across all logical processors, as a share of their total capacity.");

			ImGui::TableNextColumn();
			ImGui::TextDisabled("GPU");
			const float gpu_ms = static_cast<float>(*std::max_element(gpu_work_ms_.begin(), gpu_work_ms_.end()));
			drawAverageTime(gpu_ms, "avg queue", "Average timed work per frame on the busiest D3D12 queue.");
			drawUsage("Process load", gpu_usage_ >= 0.0 ? gpu_usage_ : gpu_busy_estimate_, 1, gpu_usage_ < 0.0);
			ImGui::SetItemTooltip("%s", gpu_usage_ >= 0.0 ? "OS utilization of the busiest GPU engine used by Showcase."
				: "Estimated from D3D12 queue timings when the OS utilization counter is unavailable.");
			ImGui::EndTable();
		}
		ImGui::PopStyleVar();
		drawFramePercentiles();
		ImGui::Spacing();
	}

	void drawAdvancedTimings()
	{
		drawFrameHistory(true);
		drawSelectedFrame();
		ImGui::Spacing();

		if (ImGui::GetContentRegionAvail().x < 600.0f)
		{
			drawCpuFrameTimes();
			ImGui::Spacing();
			drawGpuQueueTimes();
		}
		else if (ImGui::BeginTable("Timing breakdowns", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV))
		{
			ImGui::TableSetupColumn("CPU", ImGuiTableColumnFlags_WidthStretch, 1.7f);
			ImGui::TableSetupColumn("GPU", ImGuiTableColumnFlags_WidthStretch, 1.0f);
			ImGui::TableNextColumn();
			drawCpuFrameTimes();
			ImGui::TableNextColumn();
			drawGpuQueueTimes();
			ImGui::EndTable();
		}
	}

	void drawAdvancedMemory(render::IRenderDevice& render_device, const std::string& scene_name)
	{
		const bool mark_baseline = drawProfileButton("Mark Baseline");
		const render::VideoMemoryStatistics video_memory = render_device.getVideoMemoryStatistics();
		std::vector<core::DebugStatSample> allocations = core::DebugStats::getSnapshot();
		std::erase_if(allocations, [](const core::DebugStatSample& stat) { return stat.type != core::EDebugStatType::kMemory; });
		if (mark_baseline)
		{
			process_memory_ = readProcessMemory(GetCurrentProcess());
			memory_baseline_ = { process_memory_, video_memory, allocations, scene_name, true };
		}
		ImGui::SetItemTooltip("Save the displayed memory readings for comparison.");
		if (memory_baseline_.marked)
		{
			ImGui::SameLine();
			if (drawProfileButton("Clear Baseline"))
			{
				memory_baseline_ = {};
			}
			else
			{
				ImGui::SameLine();
				ImGui::TextDisabled("Baseline: %s", memory_baseline_.scene_name.c_str());
			}
		}

		const int delta_column = memory_baseline_.marked ? 1 : 0;
		ImGui::SeparatorText("Process RAM");
		if (ImGui::BeginTable("Process memory", 2 + delta_column, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
		{
			ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Size (MiB)");
			if (memory_baseline_.marked)
			{
				ImGui::TableSetupColumn("Change (MiB)");
			}
			ImGui::TableHeadersRow();
			drawProcessMemory("Working set", process_memory_.working_set, memory_baseline_.process.working_set,
				"Showcase memory currently resident in physical RAM.");
			drawProcessMemory("Private bytes", process_memory_.private_bytes, memory_baseline_.process.private_bytes,
				"Memory committed exclusively to Showcase, including nonresident memory.");
			ImGui::EndTable();
		}

		ImGui::SeparatorText("GPU memory / DXGI budgets");
		if (ImGui::BeginTable("GPU memory", 4 + delta_column, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
		{
			ImGui::TableSetupColumn("Segment", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Used (MiB)");
			if (memory_baseline_.marked)
			{
				ImGui::TableSetupColumn("Change (MiB)");
			}
			ImGui::TableSetupColumn("Budget (MiB)");
			ImGui::TableSetupColumn("Budget used");
			ImGui::TableHeadersRow();
			drawVideoMemory("Local", video_memory.local, memory_baseline_.video.local);
			drawVideoMemory("Non-local", video_memory.non_local, memory_baseline_.video.non_local);
			ImGui::EndTable();
		}
		drawTrackedMemory(allocations);
	}

	void drawModeButton()
	{
		if (drawProfileButton(advanced_ ? "Simple" : "Advanced"))
		{
			advanced_ = !advanced_;
			restore_advanced_size_ = advanced_;
			ImGui::MarkIniSettingsDirty();
		}
	}

	~Statistics()
	{
		if (gpu_query_)
		{
			PdhCloseQuery(gpu_query_);
		}
	}

private:
	struct ProcessMemory
	{
		uint64_t working_set = 0;
		uint64_t private_bytes = 0;
		bool available = false;
	};

	struct MemoryBaseline
	{
		ProcessMemory process;
		render::VideoMemoryStatistics video;
		std::vector<core::DebugStatSample> allocations;
		std::string scene_name;
		bool marked = false;
	};

	static constexpr std::chrono::seconds kFramePercentileWindow{ 10 };
	static constexpr std::chrono::milliseconds kFramePercentileRefresh{ 500 };

	struct FrameInterval
	{
		core::TimingStatistics::Clock::time_point recorded_at;
		float milliseconds;
	};

	struct FramePercentiles
	{
		float p95_ms = 0.0f;
		float p99_ms = 0.0f;
		size_t sample_count = 0;
	};

	void discardExpiredFrameIntervals(core::TimingStatistics::Clock::time_point now)
	{
		const core::TimingStatistics::Clock::time_point cutoff = now - kFramePercentileWindow;
		while (!frame_intervals_.empty() && frame_intervals_.front().recorded_at < cutoff)
		{
			frame_intervals_.pop_front();
		}
	}

	void updateFramePercentiles(core::TimingStatistics::Clock::time_point now)
	{
		if (now < next_frame_percentile_refresh_)
		{
			return;
		}
		next_frame_percentile_refresh_ = now + kFramePercentileRefresh;
		discardExpiredFrameIntervals(now);

		frame_percentiles_ = {};
		frame_percentile_samples_.clear();
		if (frame_intervals_.empty())
		{
			return;
		}
		for (const FrameInterval& frame : frame_intervals_)
		{
			frame_percentile_samples_.push_back(frame.milliseconds);
		}
		const size_t sample_count = frame_percentile_samples_.size();
		const auto select_percentile = [this, sample_count](size_t percentile)
		{
			// Convert the one-based nearest rank to a zero-based index.
			const size_t index = (sample_count * percentile + 99) / 100 - 1;
			const std::vector<float>::iterator sample = frame_percentile_samples_.begin() + static_cast<std::ptrdiff_t>(index);
			std::nth_element(frame_percentile_samples_.begin(), sample, frame_percentile_samples_.end());
			return *sample;
		};
		frame_percentiles_ = { select_percentile(95), select_percentile(99), sample_count };
	}

	void drawFramePercentiles()
	{
		updateFramePercentiles(core::TimingStatistics::Clock::now());
		ImGui::TextDisabled("Frame time (10 s)");
		ImGui::SameLine(0.0f, 16.0f);
		drawFramePercentile(95, frame_percentiles_.p95_ms);
		ImGui::SameLine(0.0f, 16.0f);
		drawFramePercentile(99, frame_percentiles_.p99_ms);
	}

	void drawFramePercentile(unsigned int percentile, float milliseconds) const
	{
		ImGui::Text("P%u", percentile);
		ImGui::SameLine();
		if (frame_percentiles_.sample_count == 0)
		{
			ImGui::TextDisabled("-- ms");
			return;
		}
		ImGui::TextColored(getFrameTimeColor(milliseconds), "%.2f ms", milliseconds);
		ImGui::SetItemTooltip("At least %u%% of the %zu sampled frame intervals took this long or less.",
			percentile, frame_percentiles_.sample_count);
	}

	static void drawAverageTime(float milliseconds, const char* label, const char* description)
	{
		if (milliseconds >= 0.0f)
		{
			ImGui::TextColored(getFrameTimeColor(milliseconds), "%.2f ms", milliseconds);
			ImGui::SameLine();
			ImGui::TextDisabled("%s", label);
		}
		else
		{
			ImGui::TextDisabled("-- ms");
		}
		ImGui::SetItemTooltip("%s", description);
	}

	void drawCpuFrameTimes()
	{
		ImGui::SeparatorText("CPU main thread");
		if (drawProfileButton("Reset Peaks##CpuMainThread"))
		{
			cpu_frame_times_.resetMaximum();
			cpu_update_times_.resetMaximum();
			cpu_render_times_.resetMaximum();
			cpu_ui_times_.resetMaximum();
			cpu_present_times_.resetMaximum();
		}
		ImGui::SetItemTooltip("Start tracking main-thread peaks from the latest frame.");
		if (!ImGui::BeginTable("CPU frame phases", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
		{
			return;
		}
		ImGui::TableSetupColumn("Phase", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Last ms");
		ImGui::TableSetupColumn("Avg ms");
		ImGui::TableSetupColumn("Peak ms");
		ImGui::TableHeadersRow();

		const auto draw_phase = [](const char* name, const core::TimingStatistics& timing, const char* description)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(name);
			ImGui::SetItemTooltip("%s", description);
			ImGui::TableNextColumn();
			ImGui::Text("%.2f", timing.getLatest());
			ImGui::TableNextColumn();
			ImGui::Text("%.2f", timing.getAverage());
			ImGui::TableNextColumn();
			ImGui::Text("%.2f", timing.getMaximum());
		};
		draw_phase("Before Present", cpu_frame_times_, "Total before Present. Includes Update, Render, UI, and additional work.");
		draw_phase("Update", cpu_update_times_, "Scene transition work on the main thread, input, and game and scene updates.");
		draw_phase("Render", cpu_render_times_, "CPU time inside the renderer, including command recording and submission.");
		draw_phase("UI", cpu_ui_times_, "Debug menu construction and rendering the game overlay and ImGui.");
		draw_phase("Present", cpu_present_times_, "CPU time spent in the swap chain Present call, including waits.");
		ImGui::EndTable();
	}

	void drawSelectedFrame()
	{
		if (selected_frame_.frame_number == 0)
		{
			ImGui::TextDisabled("Click the graph to inspect a frame.");
			return;
		}

		ImGui::Text("Selected frame #%llu", static_cast<unsigned long long>(selected_frame_.frame_number));
		ImGui::SameLine();
		ImGui::TextColored(getFrameTimeColor(selected_frame_.worst_ms), "%.2f ms", selected_frame_.worst_ms);
		ImGui::SetItemTooltip("Interval until the next engine tick, including work outside the CPU phases below.");
		ImGui::SameLine();
		if (drawProfileButton("Clear"))
		{
			selected_frame_ = {};
			return;
		}

		constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg;
		if (ImGui::BeginTable("Selected frame CPU phases", 4, kFlags))
		{
			const CpuFrameTimes& cpu = selected_frame_.cpu;
			const auto draw_phase = [](const char* label, float milliseconds)
			{
				ImGui::TableNextColumn();
				ImGui::TextDisabled("%s", label);
				ImGui::Text("%.2f ms", milliseconds);
			};
			draw_phase("Update", cpu.update_ms);
			draw_phase("Render", cpu.render_ms);
			draw_phase("UI", cpu.ui_ms);
			draw_phase("Present", cpu.present_ms);
			ImGui::EndTable();
		}
	}

	void drawGpuQueueTimes() const
	{
		ImGui::SeparatorText("GPU queues");
		ImGui::SetItemTooltip("Timed command-list work averaged per frame over the sample interval. Queues can overlap.");
		if (!ImGui::BeginTable("GPU queue timings", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
		{
			return;
		}
		ImGui::TableSetupColumn("Queue", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Avg ms/frame");
		ImGui::TableHeadersRow();

		constexpr const char* kQueueNames[] = { "Direct", "Compute", "Copy" };
		for (size_t index = 0; index < gpu_work_ms_.size(); ++index)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(kQueueNames[index]);
			ImGui::TableNextColumn();
			if (gpu_work_ms_[index] >= 0.0)
			{
				ImGui::Text("%.2f", gpu_work_ms_[index]);
			}
			else
			{
				ImGui::TextDisabled("--");
				ImGui::SetItemTooltip("No timed command lists completed on this queue during the sample interval.");
			}
		}
		ImGui::EndTable();
	}

	static constexpr int kFrameHistoryBucketMs = 20;
	static constexpr int kFrameHistoryBucketCount = 250;

	struct FrameHistoryBucket
	{
		int64_t index = -1;
		uint64_t frame_number = 0;
		float worst_ms = 0.0f;
		CpuFrameTimes cpu = {};
	};

	using FrameHistory = std::array<FrameHistoryBucket, kFrameHistoryBucketCount>;

	struct FrameEvent
	{
		EFrameEvent type;
		std::string detail;
		int64_t bucket_index = -1;
		uint64_t frame_number = 0;
	};

	struct FrameEventStyle
	{
		const char* label;
		ImVec4 color;
	};

	static FrameEventStyle getFrameEventStyle(EFrameEvent type)
	{
		switch (type)
		{
		case EFrameEvent::kSceneLoadScheduled: return { "Scene load scheduled", ImVec4(0.54f, 0.75f, 0.97f, 1.0f) };
		case EFrameEvent::kSceneActivated: return { "Scene activated", kNormalMetricColor };
		case EFrameEvent::kSceneLoadFailed: return { "Scene load failed", kCriticalMetricColor };
		case EFrameEvent::kRenderTargetsResized: return { "Render targets resized", kElevatedMetricColor };
		case EFrameEvent::kGpuCaptureStarted: return { "GPU capture started", ImVec4(0.78f, 0.65f, 0.95f, 1.0f) };
		}
		return { "Frame event", ImVec4(1.0f, 1.0f, 1.0f, 1.0f) };
	}

	static ImVec4 getFrameRateColor(float fps)
	{
		if (fps <= 30.0f)
		{
			return kCriticalMetricColor;
		}
		if (fps < 90.0f)
		{
			return kElevatedMetricColor;
		}
		return kNormalMetricColor;
	}

	static ImVec4 getFrameTimeColor(float milliseconds)
	{
		return milliseconds > 0.0f ? getFrameRateColor(std::round(1000.0f / milliseconds)) : kNormalMetricColor;
	}

	static FrameHistoryBucket getFrameBucket(const FrameHistory& history, int64_t index)
	{
		if (index < 0)
		{
			return {};
		}
		const FrameHistoryBucket& bucket = history[static_cast<size_t>(index % kFrameHistoryBucketCount)];
		return bucket.index == index ? bucket : FrameHistoryBucket{};
	}

	static void drawFrameEventMarkers(const std::deque<FrameEvent>& events, int64_t first_bucket, float width)
	{
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const float height = ImGui::GetTextLineHeight() * 0.85f;
		ImGui::Dummy(ImVec2(width, height));

		ImDrawList& draw_list = *ImGui::GetWindowDrawList();
		const ImVec2 end(origin.x + width, origin.y + height);
		draw_list.AddRectFilled(origin, end, ImGui::GetColorU32(ImGuiCol_FrameBg, 0.55f));

		const float segment_width = width / kFrameHistoryBucketCount;
		const auto get_x = [=](const FrameEvent& event)
		{
			return origin.x + segment_width * (static_cast<float>(event.bucket_index - first_bucket) + 0.5f);
		};
		draw_list.PushClipRect(origin, end, true);
		for (const FrameEvent& event : events)
		{
			const float x = get_x(event);
			const ImU32 color = ImGui::GetColorU32(getFrameEventStyle(event.type).color);
			draw_list.AddTriangleFilled(ImVec2(x - 4.0f, origin.y + 2.0f), ImVec2(x + 4.0f, origin.y + 2.0f), ImVec2(x, end.y - 1.0f), color);
		}
		draw_list.PopClipRect();
		if (!ImGui::IsItemHovered())
		{
			return;
		}

		const float mouse_x = ImGui::GetMousePos().x;
		const auto is_near_cursor = [&](const FrameEvent& event) { return std::abs(get_x(event) - mouse_x) <= 6.0f; };
		const std::deque<FrameEvent>::const_iterator hovered = std::find_if(events.begin(), events.end(), is_near_cursor);
		if (hovered == events.end() || !ImGui::BeginTooltip())
		{
			return;
		}
		for (std::deque<FrameEvent>::const_iterator event = hovered; event != events.end() && is_near_cursor(*event); ++event)
		{
			const FrameEventStyle style = getFrameEventStyle(event->type);
			ImGui::TextColored(style.color, "%s", style.label);
			if (event->frame_number != 0)
			{
				ImGui::SameLine();
				ImGui::TextDisabled("Frame #%llu", static_cast<unsigned long long>(event->frame_number));
			}
			if (!event->detail.empty())
			{
				ImGui::TextUnformatted(event->detail.c_str());
			}
		}
		ImGui::EndTooltip();
	}

	void drawFrameHistory(bool selectable = false)
	{
		const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
		ImGui::TextUnformatted("Frame history (5 s)");
		ImGui::SameLine();
		if (drawProfileButton(frozen_frame_bucket_ >= 0 ? "Resume###FrameHistory" : "Freeze###FrameHistory", frozen_frame_bucket_ >= 0))
		{
			if (frozen_frame_bucket_ >= 0)
			{
				frozen_frame_bucket_ = -1;
			}
			else
			{
				frozen_frame_history_ = frame_history_;
				frozen_frame_events_ = frame_events_;
				frozen_frame_bucket_ = latest_frame_bucket_;
			}
		}
		const bool frozen = frozen_frame_bucket_ >= 0;
		ImGui::SetItemTooltip("%s", frozen ? "Show live frame history." : "Hold the current graph while Showcase keeps running.");
		const FrameHistory& history = frozen ? frozen_frame_history_ : frame_history_;
		const int64_t latest = frozen ? frozen_frame_bucket_ : latest_frame_bucket_;
		const int64_t first = latest - kFrameHistoryBucketCount + 1;
		std::array<float, kFrameHistoryBucketCount> times;
		for (size_t offset = 0; offset < times.size(); ++offset)
		{
			times[offset] = getFrameBucket(history, first + static_cast<int64_t>(offset)).worst_ms;
		}
		const auto peak_sample = std::max_element(times.begin(), times.end());
		const int peak_offset = static_cast<int>(peak_sample - times.begin());
		const float worst_ms = *peak_sample;
		const std::string peak = worst_ms > 0.0f ? std::format("Max frame {:.1f} ms", worst_ms) : "Max frame -- ms";
		ImGui::SameLine(right - ImGui::CalcTextSize(peak.c_str()).x);
		const ImVec4 peak_color = worst_ms > 0.0f ? getFrameTimeColor(worst_ms)
			: ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
		ImGui::TextColored(peak_color, "%s", peak.c_str());
		ImGui::SetItemTooltip("Longest frame in the last 5 seconds.");
		const float width = ImGui::GetContentRegionAvail().x;
		if (width < 1.0f)
		{
			return;
		}
		if (selectable)
		{
			drawFrameEventMarkers(frozen ? frozen_frame_events_ : frame_events_, first, width);
		}

		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const float height = (selectable ? 4.0f : 3.0f) * ImGui::GetTextLineHeight();
		if (selectable)
		{
			ImGui::InvisibleButton("##InspectFrame", ImVec2(width, height));
		}
		else
		{
			ImGui::Dummy(ImVec2(width, height));
		}
		const bool select_frame = selectable && ImGui::IsItemClicked(ImGuiMouseButton_Left);
		const bool hovered = ImGui::IsItemHovered();
		ImDrawList& draw_list = *ImGui::GetWindowDrawList();
		draw_list.AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), ImGui::GetColorU32(ImGuiCol_FrameBg));

		const float segment_width = width / kFrameHistoryBucketCount;
		const float scale = (std::max)(1.0f, worst_ms * kTimingScaleHeadroom);
		const auto get_point = [=](int offset, float time_ms)
		{
			return ImVec2(origin.x + segment_width * (static_cast<float>(offset) + 0.5f),
				origin.y + (height - 1.0f) * (1.0f - time_ms / scale));
		};
		const ImVec2 mouse = ImGui::GetMousePos();
		int hovered_offset = hovered ? std::clamp(static_cast<int>((mouse.x - origin.x) / segment_width), 0, kFrameHistoryBucketCount - 1) : -1;
		constexpr float kPickRadius = 8.0f;
		float closest_distance_squared = kPickRadius * kPickRadius;
		constexpr int kMaxLineGapMs = 200;
		ImVec2 previous_point;
		int previous_offset = -1;
		draw_list.PushClipRect(origin, ImVec2(origin.x + width, origin.y + height), true);
		for (int offset = 0; offset < kFrameHistoryBucketCount; ++offset)
		{
			const float time_ms = times[static_cast<size_t>(offset)];
			if (time_ms <= 0.0f)
			{
				continue;
			}
			const ImVec2 point = get_point(offset, time_ms);
			if (selectable && hovered)
			{
				const float dx = point.x - mouse.x;
				const float dy = point.y - mouse.y;
				const float distance_squared = dx * dx + dy * dy;
				if (distance_squared < closest_distance_squared)
				{
					closest_distance_squared = distance_squared;
					hovered_offset = offset;
				}
			}
			const ImU32 color = ImGui::GetColorU32(getFrameTimeColor(time_ms));
			if (previous_offset >= 0 && (offset - previous_offset) * kFrameHistoryBucketMs <= kMaxLineGapMs)
			{
				draw_list.AddLine(previous_point, point, color, 1.5f);
			}
			else
			{
				draw_list.AddCircleFilled(point, 1.5f, color);
			}
			if (offset == peak_offset)
			{
				draw_list.AddCircleFilled(point, 2.5f, color);
			}
			previous_point = point;
			previous_offset = offset;
		}
		const FrameHistoryBucket hovered_frame = hovered ? getFrameBucket(history, first + hovered_offset) : FrameHistoryBucket{};
		if (select_frame && hovered_frame.frame_number != 0)
		{
			selected_frame_ = hovered_frame;
		}
		if (selectable && selected_frame_.frame_number != 0 && selected_frame_.index >= first && selected_frame_.index <= latest &&
			getFrameBucket(history, selected_frame_.index).frame_number == selected_frame_.frame_number)
		{
			const int offset = static_cast<int>(selected_frame_.index - first);
			const ImVec2 point = get_point(offset, selected_frame_.worst_ms);
			const ImU32 color = ImGui::GetColorU32(kNormalMetricColor);
			draw_list.AddLine(ImVec2(point.x, origin.y), ImVec2(point.x, origin.y + height), color);
			draw_list.AddCircle(point, 4.0f, color, 0, 1.5f);
		}
		draw_list.PopClipRect();
		if (hovered_frame.frame_number != 0 && (!selectable || hovered_frame.frame_number != selected_frame_.frame_number))
		{
			const float seconds_from_end = (kFrameHistoryBucketCount - 1 - hovered_offset) * (kFrameHistoryBucketMs / 1000.0f);
			ImGui::SetTooltip("Frame #%llu  /  %.2f ms\n%.2f s %s\nSlowest frame in this %d ms interval",
				static_cast<unsigned long long>(hovered_frame.frame_number), hovered_frame.worst_ms, seconds_from_end,
				frozen ? "before freeze" : "ago", kFrameHistoryBucketMs);
		}
	}

	static void drawTimingBar(const char* label, float milliseconds, float scale_ms, float bar_left, const char* tooltip)
	{
		const ImVec4 color = getFrameTimeColor(milliseconds);
		ImGui::TextUnformatted(label);
		ImGui::SameLine();
		if (milliseconds >= 0.0f)
		{
			ImGui::TextColored(color, "%.1f ms", milliseconds);
		}
		else
		{
			ImGui::TextDisabled("-- ms");
		}
		ImGui::SameLine(bar_left);
		drawSegmentedMeter(milliseconds / scale_ms, color);
		ImGui::SetItemTooltip("%s\nScale 0 to %.1f ms", tooltip, scale_ms);
	}

	static ImVec4 getUsageColor(double usage)
	{
		if (usage >= 90.0)
		{
			return kCriticalMetricColor;
		}
		if (usage >= 65.0)
		{
			return kElevatedMetricColor;
		}
		return kNormalMetricColor;
	}

	static void drawSegmentedMeter(float fraction, const ImVec4& color)
	{
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const float width = ImGui::GetContentRegionAvail().x;
		const float height = ImGui::GetTextLineHeight();
		ImGui::Dummy(ImVec2(width, height));

		constexpr int kSegmentCount = 18;
		const float segment_width = width / kSegmentCount;
		const float filled_width = width * std::clamp(fraction, 0.0f, 1.0f);
		const float top = origin.y + height * 0.2f;
		const float bottom = origin.y + height * 0.8f;
		const ImU32 track = ImGui::GetColorU32(ImGuiCol_FrameBg);
		const ImU32 fill = ImGui::GetColorU32(color);
		ImDrawList& draw_list = *ImGui::GetWindowDrawList();
		for (int index = 0; index < kSegmentCount; ++index)
		{
			const float left = origin.x + segment_width * index;
			const float right = left + segment_width * 0.88f;
			draw_list.AddRectFilled(ImVec2(left, top), ImVec2(right, bottom), track);
			const float fill_right = (std::min)(right, origin.x + filled_width);
			if (fill_right > left)
			{
				draw_list.AddRectFilled(ImVec2(left, top), ImVec2(fill_right, bottom), fill);
			}
		}
	}

	static void drawMemoryMeter(const char* label, uint64_t usage, uint64_t capacity, float bar_left, const char* tooltip)
	{
		if (capacity == 0)
		{
			ImGui::TextDisabled("%s  --", label);
			return;
		}
		ImGui::Text("%s  %.1f / %.1f GiB", label, usage / kBytesPerGiB, capacity / kBytesPerGiB);
		ImGui::SameLine(bar_left);
		const double fraction = static_cast<double>(usage) / static_cast<double>(capacity);
		drawSegmentedMeter(static_cast<float>(fraction), getUsageColor(fraction * 100.0));
		ImGui::SetItemTooltip("%s\n%.0f / %.0f MiB", tooltip, usage / kBytesPerMiB, capacity / kBytesPerMiB);
	}

	void drawSimpleMemory(render::IRenderDevice& render_device) const
	{
		ImGui::Separator();
		const float bar_left = ImGui::GetCursorPosX() + ImGui::CalcTextSize("GPU local  000.0 / 000.0 GiB").x + ImGui::GetStyle().ItemSpacing.x;
		drawMemoryMeter("RAM", process_memory_.working_set, process_memory_.available ? physical_memory_ : 0, bar_left,
			"Showcase working set relative to total system RAM.");
		const render::VideoMemorySegment local = render_device.getVideoMemoryStatistics().local;
		drawMemoryMeter("GPU local", local.usage, local.available ? local.budget : 0, bar_left, "Local GPU memory usage relative to the DXGI budget.");
	}

	static void drawMemoryChange(double bytes, double baseline_bytes, bool comparable)
	{
		if (!comparable)
		{
			ImGui::TextDisabled("--");
			ImGui::SetItemTooltip("One of the readings is unavailable.");
			return;
		}

		const double change_mib = std::round((bytes - baseline_bytes) / kBytesPerMiB * 100.0) / 100.0;
		if (change_mib == 0.0)
		{
			ImGui::TextDisabled("0.00");
		}
		else
		{
			ImGui::TextColored(change_mib > 0.0 ? kElevatedMetricColor : kNormalMetricColor, "%+.2f", change_mib);
		}
		ImGui::SetItemTooltip("Baseline: %.2f MiB", baseline_bytes / kBytesPerMiB);
	}

	static void drawMemorySize(uint64_t bytes, bool available)
	{
		if (available)
		{
			ImGui::Text("%.2f", bytes / kBytesPerMiB);
		}
		else
		{
			ImGui::TextDisabled("--");
		}
	}

	void drawProcessMemory(const char* label, uint64_t bytes, uint64_t baseline_bytes, const char* description) const
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(label);
		ImGui::SetItemTooltip("%s", description);
		ImGui::TableNextColumn();
		drawMemorySize(bytes, process_memory_.available);
		if (memory_baseline_.marked)
		{
			ImGui::TableNextColumn();
			drawMemoryChange(static_cast<double>(bytes), static_cast<double>(baseline_bytes),
				process_memory_.available && memory_baseline_.process.available);
		}
	}

	static void drawUsage(const char* label, double usage, int precision = 1, bool estimated = false)
	{
		ImGui::TextUnformatted(label);
		ImGui::SameLine();
		if (usage >= 0.0)
		{
			ImGui::TextColored(getUsageColor(usage), "%s%.*f%%", estimated ? "~" : "", precision, usage);
		}
		else
		{
			ImGui::TextDisabled("--");
		}
	}

	void drawVideoMemory(const char* label, const render::VideoMemorySegment& segment, const render::VideoMemorySegment& baseline) const
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(label);
		ImGui::TableNextColumn();
		drawMemorySize(segment.usage, segment.available);
		if (memory_baseline_.marked)
		{
			ImGui::TableNextColumn();
			drawMemoryChange(static_cast<double>(segment.usage), static_cast<double>(baseline.usage), segment.available && baseline.available);
		}
		ImGui::TableNextColumn();
		drawMemorySize(segment.budget, segment.available);
		ImGui::TableNextColumn();
		if (segment.available && segment.budget > 0)
		{
			const double usage = 100.0 * static_cast<double>(segment.usage) / static_cast<double>(segment.budget);
			ImGui::TextColored(getUsageColor(usage), "%.1f%%", usage);
		}
		else
		{
			ImGui::TextDisabled("--");
		}
	}

	void drawTrackedMemory(const std::vector<core::DebugStatSample>& allocations) const
	{
		ImGui::SeparatorText("CPU allocations for GPU resources");
		if (allocations.empty())
		{
			ImGui::TextDisabled("No tracked allocations.");
			return;
		}
		const int column_count = memory_baseline_.marked ? 3 : 2;
		if (!ImGui::BeginTable("Tracked memory", column_count, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
		{
			return;
		}
		ImGui::TableSetupColumn("Counter", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Size (MiB)");
		if (memory_baseline_.marked)
		{
			ImGui::TableSetupColumn("Change (MiB)");
		}
		ImGui::TableHeadersRow();
		for (const core::DebugStatSample& stat : allocations)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(stat.name.c_str());
			ImGui::TableNextColumn();
			ImGui::Text("%.2f", stat.value / kBytesPerMiB);
			if (memory_baseline_.marked)
			{
				const std::vector<core::DebugStatSample>& baseline = memory_baseline_.allocations;
				const auto same_pool = [&stat](const core::DebugStatSample& entry) { return entry.group == stat.group && entry.name == stat.name; };
				const std::vector<core::DebugStatSample>::const_iterator match = std::find_if(baseline.begin(), baseline.end(), same_pool);
				const double baseline_bytes = match == baseline.end() ? 0.0 : static_cast<double>(match->value);
				ImGui::TableNextColumn();
				drawMemoryChange(static_cast<double>(stat.value), baseline_bytes, true);
			}
		}
		ImGui::EndTable();
	}

	static ProcessMemory readProcessMemory(HANDLE process)
	{
		PROCESS_MEMORY_COUNTERS_EX memory = {};
		memory.cb = sizeof(memory);
		const bool available = K32GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)) != FALSE;
		return { memory.WorkingSetSize, memory.PrivateUsage, available };
	}

	void sample(render::IRenderDevice& render_device, uint64_t now_ms)
	{
		const HANDLE process = GetCurrentProcess();
		process_memory_ = readProcessMemory(process);
		MEMORYSTATUSEX system_memory = {};
		system_memory.dwLength = sizeof(system_memory);
		physical_memory_ = GlobalMemoryStatusEx(&system_memory) ? system_memory.ullTotalPhys : 0;

		FILETIME creation = {}, exit = {}, kernel = {}, user = {};
		cpu_usage_ = -1.0;
		if (GetProcessTimes(process, &creation, &exit, &kernel, &user))
		{
			const uint64_t kernel_ticks = (static_cast<uint64_t>(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime;
			const uint64_t user_ticks = (static_cast<uint64_t>(user.dwHighDateTime) << 32) | user.dwLowDateTime;
			const uint64_t ticks = kernel_ticks + user_ticks;
			const DWORD processor_count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
			if (previous_cpu_ticks_ != 0 && processor_count > 0)
			{
				const double capacity = static_cast<double>(now_ms - last_sample_ms_) * 10'000.0 * processor_count;
				cpu_usage_ = std::clamp(100.0 * static_cast<double>(ticks - previous_cpu_ticks_) / capacity, 0.0, 100.0);
			}
			previous_cpu_ticks_ = ticks;
		}
		else
		{
			previous_cpu_ticks_ = 0;
		}

		gpu_usage_ = sampleGpuUsage();
		gpu_busy_estimate_ = -1.0;
		const render::GpuWorkStatistics gpu_work = render_device.getGpuWorkStatistics();
		const uint64_t frames = frame_count_ - previous_frame_count_;
		for (size_t index = 0; index < gpu_work.size(); ++index)
		{
			const render::GpuQueueWork& work = gpu_work[index];
			const render::GpuQueueWork& previous = previous_gpu_work_[index];
			gpu_work_ms_[index] = -1.0;
			if (last_sample_ms_ != 0 && frames != 0 && work.command_lists > previous.command_lists)
			{
				const double work_ms = static_cast<double>(work.microseconds - previous.microseconds) / 1000.0;
				gpu_work_ms_[index] = work_ms / static_cast<double>(frames);
				const double queue_busy = 100.0 * work_ms / static_cast<double>(now_ms - last_sample_ms_);
				gpu_busy_estimate_ = (std::max)(gpu_busy_estimate_, (std::min)(queue_busy, 100.0));
			}
		}
		previous_gpu_work_ = gpu_work;
		previous_frame_count_ = frame_count_;
		last_sample_ms_ = now_ms;
	}

	double sampleGpuUsage()
	{
		if (!gpu_query_ && PdhOpenQueryW(nullptr, 0, &gpu_query_) != ERROR_SUCCESS)
		{
			return -1.0;
		}
		if (!gpu_counter_ &&
			PdhAddEnglishCounterW(gpu_query_, LR"(\GPU Engine(*)\Utilization Percentage)", 0, &gpu_counter_) != ERROR_SUCCESS)
		{
			return -1.0;
		}
		if (PdhCollectQueryData(gpu_query_) != ERROR_SUCCESS)
		{
			return -1.0;
		}

		DWORD bytes = 0;
		DWORD count = 0;
		if (PdhGetFormattedCounterArrayW(gpu_counter_, PDH_FMT_DOUBLE, &bytes, &count, nullptr) != PDH_MORE_DATA)
		{
			return -1.0;
		}
		gpu_values_.resize((bytes + sizeof(PDH_FMT_COUNTERVALUE_ITEM_W) - 1) / sizeof(PDH_FMT_COUNTERVALUE_ITEM_W));
		if (PdhGetFormattedCounterArrayW(gpu_counter_, PDH_FMT_DOUBLE, &bytes, &count, gpu_values_.data()) != ERROR_SUCCESS)
		{
			return -1.0;
		}

		double usage = -1.0;
		for (DWORD index = 0; index < count; ++index)
		{
			const PDH_FMT_COUNTERVALUE_ITEM_W& item = gpu_values_[index];
			const std::wstring_view instance(item.szName);
			const int prefix_size = static_cast<int>(gpu_instance_prefix_.size());
			if ((item.FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || item.FmtValue.CStatus == PDH_CSTATUS_NEW_DATA) &&
				instance.size() >= gpu_instance_prefix_.size() &&
				CompareStringOrdinal(instance.data(), prefix_size, gpu_instance_prefix_.c_str(), prefix_size, TRUE) == CSTR_EQUAL)
			{
				usage = (std::max)(usage, item.FmtValue.doubleValue);
			}
		}
		return usage;
	}

private:
	const std::wstring gpu_instance_prefix_;
	core::TimingStatistics frame_times_;
	core::TimingStatistics cpu_frame_times_;
	core::TimingStatistics cpu_update_times_;
	core::TimingStatistics cpu_render_times_;
	core::TimingStatistics cpu_ui_times_;
	core::TimingStatistics cpu_present_times_;
	PDH_HQUERY gpu_query_ = nullptr;
	PDH_HCOUNTER gpu_counter_ = nullptr;
	std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> gpu_values_;
	render::GpuWorkStatistics previous_gpu_work_{};
	std::array<double, 3> gpu_work_ms_{ -1.0, -1.0, -1.0 };
	FrameHistory frame_history_{};
	FrameHistory frozen_frame_history_{};
	std::deque<FrameInterval> frame_intervals_;
	std::vector<float> frame_percentile_samples_;
	FramePercentiles frame_percentiles_;
	core::TimingStatistics::Clock::time_point next_frame_percentile_refresh_{};
	std::deque<FrameEvent> frame_events_;
	std::deque<FrameEvent> frozen_frame_events_;
	std::vector<FrameEvent> pending_frame_events_;
	FrameHistoryBucket selected_frame_;
	CpuFrameTimes pending_cpu_times_ = {};
	int64_t latest_frame_bucket_ = -1;
	int64_t frozen_frame_bucket_ = -1;
	uint64_t last_sample_ms_ = 0;
	uint64_t previous_cpu_ticks_ = 0;
	uint64_t frame_count_ = 0;
	uint64_t previous_frame_count_ = 0;
	ProcessMemory process_memory_;
	MemoryBaseline memory_baseline_;
	uint64_t physical_memory_ = 0;
	double cpu_usage_ = -1.0;
	double gpu_usage_ = -1.0;
	double gpu_busy_estimate_ = -1.0;
	bool cpu_times_pending_ = false;
	ImVec2 advanced_size_ = ImVec2(710.0f, 490.0f);
	bool advanced_ = false;
	bool restore_advanced_size_ = false;
	bool simple_memory_open_ = false;
};

#ifdef BOREAL_PROFILING

struct TimingNode
{
	std::string name;
	std::vector<TimingNode> children;
	const core::TimingStatistics* history = nullptr;
};


static void addTimingNode(TimingNode& root, std::string_view path, const core::TimingStatistics& history)
{
	TimingNode* node = &root;
	for (;;)
	{
		const size_t separator = path.find('/');
		const std::string_view name = path.substr(0, separator);
		const auto child = std::ranges::find(node->children, name, &TimingNode::name);
		if (child == node->children.end())
		{
			node->children.push_back({ std::string(name), {}, nullptr });
			node = &node->children.back();
		}
		else
		{
			node = &*child;
		}
		if (separator == std::string_view::npos)
		{
			node->history = &history;
			return;
		}
		path.remove_prefix(separator + 1);
	}
}


static void drawTimingValue(float milliseconds, bool measured, bool highlight)
{
	char label[32] = "--";
	if (measured)
	{
		std::snprintf(label, sizeof(label), "%.3f", milliseconds);
	}
	const float space = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(label).x;
	if (space > 0.0f)
	{
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + space);
	}
	if (!measured)
	{
		ImGui::TextDisabled("%s", label);
	}
	else if (highlight)
	{
		ImGui::TextColored(kElevatedMetricColor, "%s", label);
		ImGui::SetItemTooltip("Highest average among active sibling zones.");
	}
	else
	{
		ImGui::TextUnformatted(label);
	}
}


static void drawTimingRows(const std::vector<TimingNode>& nodes, core::TimingStatistics::Clock::time_point now, bool expand_roots = false)
{
	constexpr ImVec4 kHighlightColor(kElevatedMetricColor.x, kElevatedMetricColor.y, kElevatedMetricColor.z, 0.14f);
	float max_sibling_average = 0.0f;
	size_t active_siblings = 0;
	for (const TimingNode& node : nodes)
	{
		if (node.history && node.history->isActive(now))
		{
			max_sibling_average = (std::max)(max_sibling_average, node.history->getAverage());
			++active_siblings;
		}
	}

	for (const TimingNode& node : nodes)
	{
		const core::TimingStatistics* history = node.history;
		const bool active = history && history->isActive(now);
		const bool stale = history && !active;
		const bool highlight = active && active_siblings > 1 && max_sibling_average > 0.0f && history->getAverage() == max_sibling_average;
		const bool is_leaf = node.children.empty();
		const ImGuiTreeNodeFlags node_flags = is_leaf ? ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen :
			(expand_roots ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);

		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(0);
		if (highlight)
		{
			ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, ImGui::GetColorU32(kHighlightColor));
		}
		if (stale)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		}
		const bool expanded = ImGui::TreeNodeEx(node.name.c_str(), node_flags | ImGuiTreeNodeFlags_SpanAvailWidth);
		const std::array<float, 3> values = history
			? std::array{ history->getLatest(), history->getAverage(), history->getMaximum() } : std::array<float, 3>{};
		for (int index = 0; index < static_cast<int>(values.size()); ++index)
		{
			ImGui::TableSetColumnIndex(index + 1);
			drawTimingValue(values[index], history != nullptr, highlight && index == 1);
		}
		if (stale)
		{
			ImGui::PopStyleColor();
		}
		if (expanded && !is_leaf)
		{
			drawTimingRows(node.children, now);
			ImGui::TreePop();
		}
	}
}


static void drawTimingTable(const TimingNode& root, const char* zone_column, bool expand_roots)
{
	constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV;
	if (ImGui::BeginTable("Timing zones", 4, kFlags))
	{
		const float time_column_width = ImGui::CalcTextSize("00000.000").x;
		ImGui::TableSetupColumn(zone_column, ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_IndentEnable);
		ImGui::TableSetupColumn("Last (ms)", ImGuiTableColumnFlags_WidthFixed, time_column_width);
		ImGui::TableSetupColumn("Avg (ms)", ImGuiTableColumnFlags_WidthFixed, time_column_width);
		ImGui::TableSetupColumn("Peak (ms)", ImGuiTableColumnFlags_WidthFixed, time_column_width);
		ImGui::TableHeadersRow();
		drawTimingRows(root.children, core::TimingStatistics::Clock::now(), expand_roots);
		ImGui::EndTable();
	}
}


static void drawTimingTree(const core::Profiler::Timings& timings)
{
	if (timings.empty())
	{
		ImGui::TextDisabled("No timing samples.");
		return;
	}

	using TimingEntry = core::Profiler::Timings::value_type;
	std::vector<const TimingEntry*> entries;
	entries.reserve(timings.size());
	for (const TimingEntry& timing : timings)
	{
		entries.push_back(&timing);
	}
	std::sort(entries.begin(), entries.end(), [](const TimingEntry* left, const TimingEntry* right)
	{
		return left->second.order < right->second.order;
	});

	TimingNode root;
	for (const TimingEntry* timing : entries)
	{
		addTimingNode(root, timing->first, timing->second.statistics);
	}
	drawTimingTable(root, "Zone", false);
}

#endif


using render::RenderPassSettings;

struct PassControls
{
	const char* name;
	bool RenderPassSettings::* enabled;
	render::ERenderPass pass;
#ifdef BOREAL_PROFILING
	const char* gpu_path = nullptr;
#endif
};

#ifdef BOREAL_PROFILING
#define PASS_TIMING_PATH(name) , "/Deferred renderer/" name
#else
#define PASS_TIMING_PATH(name)
#endif

using Pass = render::ERenderPass;
static constexpr PassControls kPasses[] = {
	{ "GPU mesh culling", &RenderPassSettings::gpu_mesh_culling, Pass::kGpuMeshCulling PASS_TIMING_PATH("GPU mesh culling/Frustum culling") },
	{ "GPU sorting", &RenderPassSettings::gpu_sorting, Pass::kGpuSorting PASS_TIMING_PATH("GPU mesh culling/Sort opaque instances by depth") },
	{ "Depth prepass", &RenderPassSettings::depth_prepass, Pass::kDepthPrepass PASS_TIMING_PATH("Depth prepass") },
	{ "G-buffer", &RenderPassSettings::gbuffer, Pass::kGBuffer PASS_TIMING_PATH("G-buffer") },
	{ "Directional shadows", &RenderPassSettings::directional_shadows, Pass::kDirectionalShadows PASS_TIMING_PATH("DirectionalShadow") },
	{ "Point shadows", &RenderPassSettings::point_shadows, Pass::kPointShadows PASS_TIMING_PATH("PointShadow") },
	{ "Ambient Occlusion", &RenderPassSettings::ambient_occlusion, Pass::kSsao PASS_TIMING_PATH("Raster SSAO") },
	{ "Point light culling", &RenderPassSettings::tiled_point_lights, Pass::kPointLightCulling PASS_TIMING_PATH("Point light culling") },
	{ "Deferred lighting", &RenderPassSettings::deferred_lighting, Pass::kDeferredLighting PASS_TIMING_PATH("DeferredLighting") },
	{ "Indirect Diffuse", &RenderPassSettings::global_illumination, Pass::kGlobalIllumination },
	{ "SSGI", &RenderPassSettings::screen_space_global_illumination, Pass::kSsgi },
	{ "Point Light RSM", &RenderPassSettings::point_light_rsm, Pass::kPointRsm },
	{ "Software GI", &RenderPassSettings::software_gi, Pass::kSoftwareGi },
	{ "Sky", &RenderPassSettings::sky, Pass::kSky PASS_TIMING_PATH("Sky") },
	{ "Screen-space reflections", &RenderPassSettings::screen_space_reflections, Pass::kSsr PASS_TIMING_PATH("Screen-space reflections") },
	{ "Indirect Specular", &RenderPassSettings::software_specular_reflections, Pass::kSoftwareSpecular
		PASS_TIMING_PATH("Indirect Specular") },
	{ "Reflection composite", nullptr, Pass::kReflectionComposite PASS_TIMING_PATH("Reflection composite") },
	{ "Forward translucency", &RenderPassSettings::forward_translucency, Pass::kForwardTranslucency
		PASS_TIMING_PATH("Forward translucency/Raster translucency") },
	{ "Postprocess", &RenderPassSettings::postprocess, Pass::kPostprocess PASS_TIMING_PATH("Postprocess") },
	{ "TAA", &RenderPassSettings::taa, Pass::kTaa PASS_TIMING_PATH("Postprocess/Raster TAA") },
	{ "Exposure", &RenderPassSettings::exposure, Pass::kExposure PASS_TIMING_PATH("Postprocess/Exposure") },
	{ "Tone mapping", &RenderPassSettings::tone_mapping, Pass::kToneMapping PASS_TIMING_PATH("Postprocess/Tone mapping") },
	{ "FXAA", &RenderPassSettings::fxaa, Pass::kFxaa PASS_TIMING_PATH("Postprocess/FXAA") },
};

static_assert(std::size(kPasses) == render::kRenderPassCount);

#undef PASS_TIMING_PATH


static bool drawPassEnabled(const char* label, const PassControls& pass, RenderPassSettings& settings)
{
	if (!ImGui::Checkbox(label, &(settings.*pass.enabled)))
	{
		return false;
	}
	if (pass.pass == Pass::kGlobalIllumination && settings.global_illumination &&
		!settings.software_gi && !settings.screen_space_global_illumination && !settings.point_light_rsm)
	{
		settings.screen_space_global_illumination = true;
	}
	if (settings.taa && settings.fxaa)
	{
		if (pass.enabled == &RenderPassSettings::taa)
		{
			settings.fxaa = false;
		}
		else if (pass.enabled == &RenderPassSettings::fxaa)
		{
			settings.taa = false;
		}
	}
	return true;
}


struct PassMapNode
{
	Pass pass;
	int column;
	int row;
	const char* label = nullptr;
	EPassMapTab linked_tab = EPassMapTab::kNone;
};

using Resource = render::EPassMapResource;
using DebugView = render::EDebugRenderView;

using PassMask = render::PassMapPassMask;

constexpr PassMask passMask(Pass pass)
{
	return PassMask{ 1 } << static_cast<unsigned>(pass);
}

constexpr PassMask kGiPasses = passMask(Pass::kSsgi) | passMask(Pass::kPointRsm) | passMask(Pass::kSoftwareGi);

static bool isGiPass(Pass pass)
{
	return (kGiPasses & passMask(pass)) != 0;
}

using GiMethod = render::EGlobalIlluminationMethod;

static constexpr std::array kGiMethods = { GiMethod::kSsgi, GiMethod::kRsm, GiMethod::kSsgiWithRsm, GiMethod::kSoftwareProbes,
	GiMethod::kSoftwarePixels, GiMethod::kSsgiWithSoftwareGi };


static bool isSoftwarePixelGi(GiMethod method)
{
	return method == GiMethod::kSoftwarePixels || method == GiMethod::kSsgiWithSoftwareGi;
}


static const char* getGiMethodLabel(GiMethod method, bool compact = false)
{
	using enum GiMethod;
	switch (method)
	{
	case kNone: return "Off";
	case kSsgi: return "SSGI";
	case kRsm: return "RSM";
	case kSsgiWithRsm: return "SSGI + RSM";
	case kSoftwareProbes: return compact ? "Probes" : "Software GI (Probes)";
	case kSoftwarePixels: return compact ? "Pixel Rays" : "Software GI (Pixel Rays)";
	case kSsgiWithSoftwareGi: return "SSGI + Software GI";
	}
	return "";
}


static PassMask getGiMethodPasses(GiMethod method)
{
	switch (method)
	{
	case GiMethod::kSsgi: return passMask(Pass::kSsgi);
	case GiMethod::kRsm: return passMask(Pass::kPointRsm);
	case GiMethod::kSsgiWithRsm: return passMask(Pass::kSsgi) | passMask(Pass::kPointRsm);
	case GiMethod::kSoftwareProbes:
	case GiMethod::kSoftwarePixels:
	case GiMethod::kSsgiWithSoftwareGi: return passMask(Pass::kSoftwareGi);
	case GiMethod::kNone: return 0;
	}
	return 0;
}


static GiMethod getConfiguredGiMethod(const RenderPassSettings& settings)
{
	if (settings.software_gi)
	{
		return settings.software_gi_trace_pixels
			? (settings.software_gi_ssgi_fallback ? GiMethod::kSsgiWithSoftwareGi : GiMethod::kSoftwarePixels)
			: GiMethod::kSoftwareProbes;
	}
	if (settings.point_light_rsm)
	{
		return settings.screen_space_global_illumination && settings.ssgi_rsm_hybrid ? GiMethod::kSsgiWithRsm : GiMethod::kRsm;
	}
	return settings.screen_space_global_illumination ? GiMethod::kSsgi : GiMethod::kNone;
}


static void setConfiguredGiMethod(render::IRenderer& renderer, RenderPassSettings& settings, GiMethod method)
{
	const PassMask passes = getGiMethodPasses(method);
	settings.software_gi = (passes & passMask(Pass::kSoftwareGi)) != 0;
	settings.screen_space_global_illumination = settings.software_gi || (passes & passMask(Pass::kSsgi)) != 0;
	settings.point_light_rsm = (passes & passMask(Pass::kPointRsm)) != 0;
	settings.ssgi_rsm_hybrid = method == GiMethod::kSsgiWithRsm;
	settings.software_gi_ssgi_fallback = method == GiMethod::kSsgiWithSoftwareGi;
	if (settings.software_gi)
	{
		settings.software_gi_trace_pixels = isSoftwarePixelGi(method);
	}

	const DebugView view = renderer.getRenderSettings().debug_view;
	if (view == DebugView::kSsgiRaw || view == DebugView::kRsmGather || view == DebugView::kRsmIndirect ||
		view == DebugView::kRsmHistoryLength || view == DebugView::kSoftwareGiProbes || view == DebugView::kSoftwareGiSkyBounce)
	{
		renderer.setDebugView(DebugView::kIndirectOnly);
	}
	const Resource preview = renderer.getPassResourcePreview();
	if (preview == Resource::kRsmIndirect || preview == Resource::kSsgiIndirect || preview == Resource::kSsgiRaw ||
		preview == Resource::kSsgiSource || preview == Resource::kSoftwareGiIndirect)
	{
		renderer.setDebugView(DebugView::kFinal);
	}
}


static bool drawGiMethodPicker(const char* label, render::IRenderer& renderer, RenderPassSettings& settings, bool compact = false)
{
	const GiMethod configured = getConfiguredGiMethod(settings);
	const char* preview = configured == GiMethod::kNone ? "Select mode" : getGiMethodLabel(configured, compact);
	if (!ImGui::BeginCombo(label, preview))
	{
		ImGui::SetItemTooltip("Select the global illumination mode for live rendering.");
		return false;
	}

	bool changed = false;
	for (GiMethod method : kGiMethods)
	{
		const bool selected = method == configured;
		if (ImGui::Selectable(getGiMethodLabel(method), selected) && !selected)
		{
			setConfiguredGiMethod(renderer, settings, method);
			changed = true;
		}
		if (method == GiMethod::kSsgiWithRsm)
		{
			ImGui::SetItemTooltip("Uses RSM where screen-space rays have low coverage.");
		}
		else if (method == GiMethod::kSsgiWithSoftwareGi)
		{
			ImGui::SetItemTooltip("Trace diffuse rays in screen space first, then use Radeon Rays for misses. "
				"Available with one bounce and Sky Bounce.");
		}
		if (selected)
		{
			ImGui::SetItemDefaultFocus();
		}
	}
	ImGui::EndCombo();
	return changed;
}


using AoMethod = render::EAmbientOcclusion;
static constexpr const char* kAoMethodLabels[] = { "Raster SSAO", "Compute SSAO", "XeGTAO" };
static_assert(std::size(kAoMethodLabels) == static_cast<size_t>(AoMethod::kXeGtao) + 1);

static const char* getAoMethodLabel(AoMethod method)
{
	return kAoMethodLabels[static_cast<size_t>(method)];
}


static void drawAoMethodPicker(const char* label, render::IRenderer& renderer)
{
	const AoMethod current = renderer.getRenderSettings().ambient_occlusion;
	if (!ImGui::BeginCombo(label, getAoMethodLabel(current)))
	{
		ImGui::SetItemTooltip("Select the ambient occlusion mode for live rendering.");
		return;
	}
	for (size_t index = 0; index < std::size(kAoMethodLabels); ++index)
	{
		const auto method = static_cast<AoMethod>(index);
		const bool selected = method == current;
		if (ImGui::Selectable(kAoMethodLabels[index], selected) && !selected)
		{
			renderer.setAmbientOcclusion(method);
		}
		if (selected)
		{
			ImGui::SetItemDefaultFocus();
		}
	}
	ImGui::EndCombo();
}


struct PassMapResourceEntry
{
	const char* name;
	std::optional<DebugView> view;
	bool buffer = false;
};

static constexpr PassMapResourceEntry kPassMapResources[] = {
	{ "", std::nullopt },
	{ "Visible instance indices", std::nullopt, true },
	{ "Indirect draw arguments", std::nullopt, true },
	{ "Opaque draw indices", std::nullopt, true },
	{ "Scene depth", std::nullopt },
	{ "G-buffer albedo", DebugView::kAlbedo },
	{ "G-buffer world normals", DebugView::kWorldNormal },
	{ "G-buffer roughness / metallic", DebugView::kRoughness },
	{ "G-buffer motion vectors", DebugView::kMotionVectors },
	{ "CSM visibility", DebugView::kShadowVisibility },
	{ "Point shadow depth (first light)", std::nullopt },
	{ "Ambient occlusion", DebugView::kAmbientOcclusion },
	{ "Point light tile masks", std::nullopt, true },
	{ "RSM capture depth (first light)", std::nullopt },
	{ "RSM reflectance (first light)", std::nullopt },
	{ "RSM normals (first light)", std::nullopt },
	{ "SSGI source lighting", std::nullopt },
	{ "Scene lighting HDR", DebugView::kLightingHDR },
	{ "RSM indirect lighting", DebugView::kRsmIndirect },
	{ "SSGI filtered lighting", std::nullopt },
	{ "SSGI raw", DebugView::kSsgiRaw },
	{ "Indirect Diffuse (surface lighting)", std::nullopt },
	{ "SSR hits", DebugView::kScreenSpaceReflectionHits },
	{ "Indirect Specular (traced radiance)", std::nullopt },
	{ "Specular IBL", std::nullopt },
	{ "Specular BRDF response", std::nullopt },
	{ "Opaque HDR (reflection composite)", std::nullopt },
	{ "Reflection source weights", DebugView::kReflectionSources },
	{ "Indirect Specular contribution after blending", DebugView::kSoftwareSpecularContribution },
	{ "Postprocess HDR input", std::nullopt },
	{ "TAA resolve", std::nullopt },
	{ "Auto exposure (EV)", std::nullopt },
	{ "Tone-mapped color", std::nullopt },
	{ "Diffuse Sky HDR", std::nullopt },
};

static_assert(std::size(kPassMapResources) == render::kPassMapResourceCount);


struct PassMapLink
{
	uint32_t getId() const
	{
		return 1u + static_cast<uint32_t>(source) * static_cast<uint32_t>(render::kRenderPassCount) + static_cast<uint32_t>(target);
	}

	Pass source;
	Pass target;
	std::vector<Resource> resources;
	bool overview = false;
	bool direct = false;
	bool upstream = false;
	bool downstream = false;
};


static constexpr const char* kFrameMapColumns[] = { "Geometry", "Lighting inputs", "Lighting", "Indirect light", "Reflections", "Composition" };
static constexpr PassMapNode kFrameMapNodes[] = {
	{ Pass::kGpuMeshCulling, 0, 0 },
	{ Pass::kGpuSorting, 0, 1 },
	{ Pass::kDepthPrepass, 0, 2 },
	{ Pass::kGBuffer, 0, 4 },
	{ Pass::kDirectionalShadows, 1, 0 },
	{ Pass::kPointShadows, 1, 1 },
	{ Pass::kSsao, 1, 2 },
	{ Pass::kPointLightCulling, 1, 3 },
	{ Pass::kDeferredLighting, 2, 4 },
	{ Pass::kGlobalIllumination, 3, 0 },
	{ Pass::kPointRsm, 3, 1 },
	{ Pass::kSsgi, 3, 2 },
	{ Pass::kSoftwareGi, 3, 3 },
	{ Pass::kSky, 5, 4 },
	{ Pass::kSsr, 4, 5, "SSR" },
	{ Pass::kSoftwareSpecular, 4, 6 },
	{ Pass::kReflectionComposite, 5, 6 },
	{ Pass::kForwardTranslucency, 5, 7, "Translucency" },
	{ Pass::kPostprocess, 5, 8, "Postprocess  >", EPassMapTab::kPostprocess },
};
static constexpr unsigned kDeferredLightingInputCount = 6;
static constexpr float kPassMapBypassMargin = 12.0f;

static constexpr const char* kPostprocessMapColumns[] = {
	"Input", "Anti-aliasing (HDR)", "Exposure", "Tone Mapping", "Anti-aliasing (LDR)",
};
static constexpr PassMapNode kPostprocessMapNodes[] = {
	{ Pass::kPostprocess, 0, 1, "<  Frame HDR", EPassMapTab::kFrame },
	{ Pass::kTaa, 1, 0 },
	{ Pass::kExposure, 2, 2 },
	{ Pass::kToneMapping, 3, 1 },
	{ Pass::kFxaa, 4, 1 },
};


struct PassMapDependencies
{
	PassMask upstream = 0;
	PassMask downstream = 0;

	bool operator==(const PassMapDependencies&) const = default;
};


static PassMapDependencies getPassMapDependencies(std::span<const render::PassMapConnection> connections, Pass pass, EPassMapDependencyMode mode)
{
	if (pass == Pass::kCount)
	{
		return {};
	}
	const PassMask selected = pass == Pass::kGlobalIllumination ? passMask(pass) | kGiPasses : passMask(pass);
	PassMapDependencies chain{
		mode == EPassMapDependencyMode::kDownstream ? 0u : selected,
		mode == EPassMapDependencyMode::kUpstream ? 0u : selected
	};
	PassMapDependencies previous;
	do
	{
		previous = chain;
		for (const render::PassMapConnection& edge : connections)
		{
			if ((chain.upstream & passMask(edge.target)) != 0)
			{
				chain.upstream |= passMask(edge.source);
			}
			if ((chain.downstream & passMask(edge.source)) != 0)
			{
				chain.downstream |= passMask(edge.target);
			}
		}
	}
	while (chain != previous);
	return chain;
}


static bool isPassMapOverviewConnection(const render::PassMapConnection& edge, bool gbuffer_reads_prepass)
{
	if (edge.target == Pass::kPostprocess)
	{
		return true;
	}
	switch (edge.resource)
	{
	case Resource::kOpaqueDrawIndices: return edge.target == Pass::kDepthPrepass || !gbuffer_reads_prepass;
	case Resource::kDepth: return edge.target == Pass::kGBuffer;
	case Resource::kGBufferAlbedo: return edge.target == Pass::kDeferredLighting || edge.target == Pass::kSoftwareGi;
	case Resource::kDrawArguments:
	case Resource::kGBufferNormal:
	case Resource::kGBufferMaterial:
	case Resource::kGBufferMotion:
	case Resource::kSpecularIbl:
	case Resource::kSpecularResponse: return false;
	default: return true;
	}
}


static std::vector<PassMapLink> getPassMapLinks(std::span<const render::PassMapConnection> connections, EPassMapTab tab,
	const PassMapDependencies& dependencies, Pass focused_pass, PassMask visible_passes, bool gi_expanded)
{
	const bool gbuffer_reads_prepass = std::ranges::any_of(connections, [](const render::PassMapConnection& edge)
	{
		return edge.source == Pass::kDepthPrepass && edge.target == Pass::kGBuffer && edge.resource == Resource::kDepth;
	});
	std::vector<PassMapLink> links;
	for (const render::PassMapConnection& edge : connections)
	{
		Pass source = edge.source;
		Pass target = edge.target;
		if (!gi_expanded)
		{
			if (isGiPass(source))
			{
				source = Pass::kGlobalIllumination;
			}
			if (isGiPass(target))
			{
				target = Pass::kGlobalIllumination;
			}
			if (source == target)
			{
				continue;
			}
		}
		// Use the shared navigation card to route edges across tabs.
		if (tab == EPassMapTab::kFrame)
		{
			if (source >= Pass::kPostprocess)
			{
				continue;
			}
			target = std::min(target, Pass::kPostprocess);
		}
		else
		{
			if (target <= Pass::kPostprocess)
			{
				continue;
			}
			source = std::max(source, Pass::kPostprocess);
		}

		const PassMask endpoints = passMask(source) | passMask(target);
		if ((visible_passes & endpoints) != endpoints)
		{
			continue;
		}
		const auto same_endpoints = [source, target](const PassMapLink& link) { return link.source == source && link.target == target; };
		const auto existing = std::ranges::find_if(links, same_endpoints);
		PassMapLink& link = existing == links.end() ? links.emplace_back(PassMapLink{ source, target, {} }) : *existing;
		if (std::ranges::find(link.resources, edge.resource) == link.resources.end())
		{
			link.resources.push_back(edge.resource);
		}
		const PassMask mask = passMask(edge.source) | passMask(edge.target);
		const bool upstream = (dependencies.upstream & mask) == mask;
		const bool downstream = (dependencies.downstream & mask) == mask;
		link.overview |= isPassMapOverviewConnection(edge, gbuffer_reads_prepass);
		const PassMask focused = focused_pass == Pass::kCount ? 0 :
			(focused_pass == Pass::kGlobalIllumination ? kGiPasses : passMask(focused_pass));
		link.direct |= (upstream && (passMask(edge.target) & focused) != 0) || (downstream && (passMask(edge.source) & focused) != 0);
		link.upstream |= upstream;
		link.downstream |= downstream;
	}
	return links;
}


static unsigned getDeferredInputSlot(Pass source)
{
	// Keep the lighting input slots ordered by source row.
	switch (source)
	{
	case Pass::kDirectionalShadows: return 1;
	case Pass::kPointShadows: return 2;
	case Pass::kSsao: return 3;
	case Pass::kPointLightCulling: return 4;
	case Pass::kGBuffer: return 5;
	case Pass::kDepthPrepass: return 6;
	default: return 0;
	}
}


static bool wasPassScheduled(render::ERenderPassStatus status)
{
	using State = render::ERenderPassStatus;
	return status == State::kScheduled || status == State::kDebugOutput;
}


static bool matchesPassMapStatus(render::ERenderPassStatus status, EPassMapStatusFilter filter)
{
	using State = render::ERenderPassStatus;
	switch (filter)
	{
	case EPassMapStatusFilter::kAll: return true;
	case EPassMapStatusFilter::kExecuted: return wasPassScheduled(status);
	case EPassMapStatusFilter::kSkipped: return status != State::kPending && !wasPassScheduled(status);
	}
	return false;
}


static PassMask getPassMapVisiblePasses(const render::RenderPassFrameStatus& statuses, EPassMapStatusFilter filter)
{
	PassMask visible = 0;
	for (const PassControls& pass : kPasses)
	{
		if (pass.pass != Pass::kPostprocess && matchesPassMapStatus(statuses.get(pass.pass), filter))
		{
			visible |= passMask(pass.pass);
		}
	}
	return visible;
}


static float getPassMapGpuMilliseconds(const PassMapGpuTiming& timing, bool show_average)
{
	return show_average ? timing.average_milliseconds : timing.milliseconds;
}


static bool hasPassMapGpuTime(const PassMapGpuTiming& timing, float milliseconds)
{
	return timing.frame != 0 && std::isfinite(milliseconds) && milliseconds >= 0.0f;
}

static PassMapGpuTiming getGiGpuTiming(const render::RenderPassFrameStatus& statuses, const PassMapGpuTimings& timings)
{
	PassMapGpuTiming total;
	for (Pass pass : { Pass::kPointRsm, Pass::kSsgi, Pass::kSoftwareGi })
	{
		const PassMapGpuTiming& timing = timings[static_cast<size_t>(pass)];
		if (!wasPassScheduled(statuses.get(pass)) || timing.frame < total.frame)
		{
			continue;
		}
		if (timing.frame > total.frame)
		{
			total = {};
			total.frame = timing.frame;
		}
		total.milliseconds += timing.milliseconds;
		total.average_milliseconds += timing.average_milliseconds;
		total.sample_count += timing.sample_count;
	}
	return total;
}


static std::optional<float> getPassMapMaxGpuTime(const render::RenderPassFrameStatus& statuses, const PassMapGpuTimings& timings,
	bool show_average)
{
	std::optional<float> maximum;
	for (const PassControls& pass : kPasses)
	{
		const PassMapGpuTiming& timing = timings[static_cast<size_t>(pass.pass)];
		const float milliseconds = getPassMapGpuMilliseconds(timing, show_average);
		if (pass.pass != Pass::kPostprocess && wasPassScheduled(statuses.get(pass.pass)) && hasPassMapGpuTime(timing, milliseconds))
		{
			maximum = std::max(maximum.value_or(0.0f), milliseconds);
		}
	}
	return maximum;
}


static ImVec4 getPassMapGpuLoadColor(float milliseconds, float maximum)
{
	const float load = maximum > 0.0f ? std::clamp(milliseconds / maximum, 0.0f, 1.0f) : 0.0f;
	return load <= 0.5f ? ImLerp(kPassMapLowGpuLoadColor, kElevatedMetricColor, 2.0f * load) :
		ImLerp(kElevatedMetricColor, kCriticalMetricColor, 2.0f * load - 1.0f);
}


static const char* getPassStatusLabel(render::ERenderPassStatus state)
{
	using enum render::ERenderPassStatus;
	switch (state)
	{
	case kPending: return "Awaiting frame";
	case kDisabled: return "Disabled";
	case kScheduled: return "Scheduled";
	case kDebugOutput: return "Debug output";
	case kManualExposure: return "Manual exposure";
	case kDebugView: return "Debug view";
	case kTaaDebugView: return "TAA debug view";
	case kNeedsDeferredInputs: return "Needs deferred inputs";
	case kNeedsDeferredLighting: return "Needs deferred light";
	case kNeedsGBuffer: return "Needs G-buffer";
	case kNeedsGpuCulling: return "Needs GPU culling";
	case kNeedsPostprocess: return "Needs postprocess";
	case kNeedsToneMapping: return "Needs tone mapping";
	case kNeedsPbr: return "Needs PBR";
	case kNeedsPointShadows: return "Needs point shadows";
	case kNeedsSpecularBrdf: return "Needs specular BRDF";
	case kUsingFxaa: return "FXAA selected";
	case kUsingPointRsm: return "Point RSM selected";
	case kUsingSoftwareGi: return "Software GI selected";
	case kNoCaptures: return "No reflective captures";
	case kPreparationFailed: return "Preparation failed";
	case kNoConsumers: return "No consumers";
	case kNoInstances: return "No instances";
	case kNoActiveLight: return "No directional light";
	case kNoShadowLights: return "No shadow-casting lights";
	case kShadowBudgetZero: return "Shadow budget is zero";
	case kShadowStrengthZero: return "Shadow strength is zero";
	case kTooFewLights: return "Too few point lights";
	case kNothingToSort: return "Nothing to sort";
	case kGpuFallback: return "GPU work unavailable";
	case kNoEnvironment: return "No sky environment";
	case kNoReflectionInputs: return "No reflection inputs";
	case kNoTranslucency: return "No translucent draws";
	}
	return "";
}

#ifdef BOREAL_PROFILING

static std::span<const char* const> getPassTimingPaths(const PassControls& pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& frame)
{
	static constexpr const char* kComputeSsao[] = { "/Deferred renderer/Compute SSAO" };
	static constexpr const char* kXeGtao[] = { "/Deferred renderer/XeGTAO" };
	static constexpr const char* kComputeTaa[] = { "/Deferred renderer/Postprocess/Compute TAA" };
	static constexpr const char* kSorting[] = {
		"/Deferred renderer/GPU mesh culling/Sort opaque instances by depth",
		"/Deferred renderer/Forward translucency/Sort visible translucent draws",
		"/Deferred renderer/Point light sort/Sort point lights by distance",
	};
	static constexpr const char* kMeshCulling[] = {
		"/Deferred renderer/GPU mesh culling/Frustum culling", "/Deferred renderer/GPU occlusion depth hierarchy",
		"/Deferred renderer/GPU occlusion culling",
	};
	static constexpr const char* kSsr[] = {
		"/Deferred renderer/Screen-space reflections", "/Deferred renderer/SSR depth hierarchy",
	};
	static constexpr const char* kRsm[] = {
		"/Deferred renderer/Point light RSM", "/Deferred renderer/Prepare Point light RSM/Refit point RSM BVH",
		"/Deferred renderer/Prepare Point light RSM/Upload point RSM BVH",
	};
	static constexpr const char* kSsgi[] = {
		"/Deferred renderer/SSGI depth hierarchy",
		"/Deferred renderer/Screen-space global illumination", "/Deferred renderer/Screen-space global illumination/SSGI filter",
		"/Deferred renderer/SSGI composite", "/Deferred renderer/Hybrid GI composite",
	};
	static constexpr const char* kSoftwareGiProbes[] = {
		"/Deferred renderer/Software GI resolve", "/Deferred renderer/Software GI build BVH", "/Deferred renderer/Software GI closest hits",
		"/Deferred renderer/Software GI shadow hits",
	};
	static constexpr const char* kIndirectDiffusePixels[] = {
		"/Deferred renderer/Indirect Diffuse/Depth hierarchy", "/Deferred renderer/Indirect Diffuse/Primary Rays",
		"/Deferred renderer/Indirect Diffuse/Surface Lighting",
	};
	static constexpr const char* kDeferredLighting[] = {
		"/Deferred renderer/DeferredLighting", "/Deferred renderer/Indirect Diffuse/Primary Rays",
	};
	static constexpr const char* kPostprocess[] = {
		"/Deferred renderer/Postprocess", "/Deferred renderer/Postprocess/Raster TAA", "/Deferred renderer/Postprocess/Compute TAA",
		"/Deferred renderer/Postprocess/Exposure", "/Deferred renderer/Postprocess/FXAA",
	};

	switch (pass.pass)
	{
	case Pass::kGpuMeshCulling: return kMeshCulling;
	case Pass::kSsr: return kSsr;
	case Pass::kGpuSorting: return kSorting;
	case Pass::kPointRsm: return kRsm;
	case Pass::kSsgi: return kSsgi;
	case Pass::kSoftwareGi:
		return frame.gi_method == GiMethod::kSoftwareProbes
			? std::span<const char* const>(kSoftwareGiProbes) : std::span<const char* const>(kIndirectDiffusePixels);
	case Pass::kDeferredLighting:
		// The shared primary traversal belongs to pixel GI when it consumes the hits, and to sky lighting otherwise.
		return isSoftwarePixelGi(frame.gi_method)
			? std::span<const char* const>(kDeferredLighting).first(1) : std::span<const char* const>(kDeferredLighting);
	case Pass::kPostprocess: return kPostprocess;
	case Pass::kSsao:
		if (settings.ambient_occlusion == render::EAmbientOcclusion::kXeGtao)
		{
			return kXeGtao;
		}
		if (settings.ambient_occlusion == render::EAmbientOcclusion::kCompute)
		{
			return kComputeSsao;
		}
		break;
	case Pass::kTaa:
		if (settings.taa_implementation == render::ETaaImplementation::kCompute)
		{
			return kComputeTaa;
		}
		break;
	default: break;
	}
	return pass.gpu_path ? std::span<const char* const>(&pass.gpu_path, 1) : std::span<const char* const>{};
}


static const core::Profiler::Timing* findGpuTiming(const core::Profiler::Snapshot& timings, std::string_view path)
{
	const auto timing = std::find_if(timings.gpu.begin(), timings.gpu.end(), [path](const core::Profiler::Timings::value_type& entry)
	{
		const std::string_view recorded_path = entry.first;
		return recorded_path == path.substr(1) || recorded_path.ends_with(path);
	});
	return timing == timings.gpu.end() ? nullptr : &timing->second;
}


static void updatePassMapGpuTimings(std::span<PassMapGpuTiming> cached_timings, const core::Profiler::Snapshot& timings,
	const render::RenderSettings& settings, const render::RenderPassFrameStatus& frame)
{
	for (const PassControls& pass : kPasses)
	{
		if (pass.pass == Pass::kPostprocess)
		{
			continue;
		}
		const std::span<const char* const> paths = getPassTimingPaths(pass, settings, frame);
		if (paths.empty())
		{
			continue;
		}

		PassMapGpuTiming& cached = cached_timings[static_cast<size_t>(pass.pass)];
		if (cached.primary_path != paths.front())
		{
			cached = {};
			cached.primary_path = paths.front();
		}
		uint64_t newest_frame = 0;
		float milliseconds = 0.0f;
		float average_milliseconds = 0.0f;
		uint32_t sample_count = 0;
		for (const char* path : paths)
		{
			const core::Profiler::Timing* sample = findGpuTiming(timings, path);
			if (!sample || sample->gpu_frame == 0 || sample->gpu_frame < newest_frame)
			{
				continue;
			}
			if (sample->gpu_frame > newest_frame)
			{
				newest_frame = sample->gpu_frame;
				milliseconds = 0.0f;
				average_milliseconds = 0.0f;
				sample_count = 0;
			}
			milliseconds += sample->statistics.getLatest();
			average_milliseconds += sample->statistics.getAverage();
			++sample_count;
		}
		if (newest_frame > cached.frame || (newest_frame == cached.frame && sample_count > cached.sample_count))
		{
			cached.frame = newest_frame;
			cached.milliseconds = milliseconds;
			cached.average_milliseconds = average_milliseconds;
			cached.sample_count = sample_count;
		}
	}
}

#endif


static const char* getPassMapTextureFormat(render::ETextureFormat format)
{
	using enum render::ETextureFormat;
	switch (format)
	{
	case kRG8_Unorm: return "RG8_UNORM";
	case kRGBA8_Unorm: return "RGBA8_UNORM";
	case kRGBA8_Unorm_Srgb: return "RGBA8_UNORM_SRGB";
	case kRGBA8_Snorm: return "RGBA8_SNORM";
	case kRG16_Float: return "RG16_FLOAT";
	case kRGBA16_Float: return "RGBA16_FLOAT";
	case kRGBA16_SNorm: return "RGBA16_SNORM";
	case kRG32_Float: return "RG32_FLOAT";
	case kRGB32_Float: return "RGB32_FLOAT";
	case kRGBA32_Float: return "RGBA32_FLOAT";
	case D16_Unorm: return "D16_UNORM";
	case D24_Unorm_S8_Uint: return "D24_UNORM_S8_UINT";
	case D32_Float: return "D32_FLOAT";
	case kR32_Float: return "R32_FLOAT";
	case kR32_Uint: return "R32_UINT";
	default: return "Unknown format";
	}
}


static const PassMapResourceEntry& getPassMapResource(Resource resource)
{
	return kPassMapResources[static_cast<size_t>(resource)];
}


static bool canPreviewPassMapResource(Resource resource, const render::PassMapResourceInfos& infos)
{
	const PassMapResourceEntry& entry = getPassMapResource(resource);
	return !entry.buffer && (entry.view.has_value() || infos[static_cast<size_t>(resource)].isTexture());
}


static void showPassMapResource(render::IRenderer& renderer, Resource resource)
{
	const PassMapResourceEntry& entry = getPassMapResource(resource);
	if (entry.view)
	{
		renderer.setDebugView(*entry.view);
	}
	else
	{
		renderer.setPassResourcePreview(resource);
	}
}


static void drawPassMapResourceInfo(Resource resource, const render::PassMapResourceInfos& infos)
{
	const PassMapResourceEntry& entry = getPassMapResource(resource);
	const render::PassMapResourceInfo& info = infos[static_cast<size_t>(resource)];
	ImGui::TextUnformatted(entry.name);
	if (info.isTexture())
	{
		const char* format = getPassMapTextureFormat(info.format);
		if (info.layers > 1)
		{
			ImGui::TextDisabled("%s  |  %u x %u  |  %u slices", format, info.width, info.height, info.layers);
		}
		else
		{
			ImGui::TextDisabled("%s  |  %u x %u", format, info.width, info.height);
		}
	}
	else if (info.buffer_bytes != 0 && info.buffer_stride != 0)
	{
		ImGui::TextDisabled("%s  |  %zu elements  |  %zu bytes",
			info.indirect_arguments ? "Indexed draw arguments" : "uint32", info.buffer_bytes / info.buffer_stride, info.buffer_bytes);
	}
	else
	{
		ImGui::TextDisabled("No resource in this frame");
	}
}


static const PassControls* findPassMapPass(Pass pass)
{
	const auto found = std::ranges::find(kPasses, pass, &PassControls::pass);
	return found == std::end(kPasses) ? nullptr : found;
}


static constexpr ImVec4 kPassMapReaderColor(0.55f, 0.76f, 0.96f, 1.0f);
static constexpr ImVec4 kPassMapReadWriteColor(0.75f, 0.68f, 0.98f, 1.0f);
static constexpr ImVec4 kPassMapUpstreamColor = kPassMapReaderColor;
static constexpr ImVec4 kPassMapDownstreamColor = kNormalMetricColor;


static std::optional<ImVec4> getPassMapDependencyColor(PassMask passes, const PassMapDependencies& chain)
{
	const bool upstream = (chain.upstream & passes) == passes;
	const bool downstream = (chain.downstream & passes) == passes;
	if (upstream && downstream)
	{
		return kPassMapReadWriteColor;
	}
	if (upstream || downstream)
	{
		return upstream ? kPassMapUpstreamColor : kPassMapDownstreamColor;
	}
	return std::nullopt;
}


static bool isPassMapLinkVisible(const PassMapLink& link, Resource resource)
{
	if (resource != Resource::kNone)
	{
		return std::ranges::find(link.resources, resource) != link.resources.end();
	}
	return link.overview || link.direct;
}


static std::optional<ImVec4> getPassMapLinkColor(const PassMapLink& link, Resource resource)
{
	if (resource != Resource::kNone)
	{
		if (std::ranges::find(link.resources, resource) != link.resources.end())
		{
			return kNormalMetricColor;
		}
		return std::nullopt;
	}
	if (link.upstream && link.downstream)
	{
		return kPassMapReadWriteColor;
	}
	if (link.upstream || link.downstream)
	{
		return link.upstream ? kPassMapUpstreamColor : kPassMapDownstreamColor;
	}
	return std::nullopt;
}


static void drawPassMapAccessList(const char* label, PassMask passes, const ImVec4& color)
{
	ImGui::TextColored(color, "%s", label);
	ImGui::SetItemTooltip("Resource access in the displayed frame.");
	std::string names;
	for (const PassControls& pass : kPasses)
	{
		if ((passes & passMask(pass.pass)) == 0)
		{
			continue;
		}
		if (!names.empty())
		{
			names += ", ";
		}
		names += pass.name;
	}
	if (names.empty())
	{
		ImGui::TextDisabled("None");
	}
	else
	{
		ImGui::TextWrapped("%s", names.c_str());
	}
}


static void drawPassMapFocusControls(PassMapFocus& focus, EPassMapDependencyMode& mode, float width)
{
	const PassControls* pass = findPassMapPass(focus.pass);
	const char* label = pass ? pass->name : (focus.resource != Resource::kNone ? getPassMapResource(focus.resource).name : "Focus");
	ImGui::SetNextItemWidth(width);
	if (ImGui::BeginCombo("##PassMapFocus", label, ImGuiComboFlags_HeightLarge))
	{
		if (focus.isActive() && ImGui::Selectable("Clear focus"))
		{
			focus = {};
		}
		if (focus.pass != Pass::kCount)
		{
			ImGui::SeparatorText("Dependencies");
			for (size_t index = 0; index < std::size(kPassMapDependencyNames); ++index)
			{
				const auto option = static_cast<EPassMapDependencyMode>(index);
				const ImVec4 color = option == EPassMapDependencyMode::kUpstream ? kPassMapUpstreamColor :
					(option == EPassMapDependencyMode::kDownstream ? kPassMapDownstreamColor : ImGui::GetStyleColorVec4(ImGuiCol_Text));
				ImGui::PushStyleColor(ImGuiCol_Text, color);
				if (ImGui::Selectable(kPassMapDependencyNames[index].data(), option == mode))
				{
					mode = option;
					ImGui::MarkIniSettingsDirty();
				}
				ImGui::PopStyleColor();
			}
		}
		ImGui::SeparatorText("Resources");
		for (size_t index = 1; index < std::size(kPassMapResources); ++index)
		{
			const auto resource = static_cast<Resource>(index);
			if (ImGui::Selectable(kPassMapResources[index].name, resource == focus.resource))
			{
				focus.setResource(resource);
			}
		}
		ImGui::EndCombo();
	}
	ImGui::SetItemTooltip("Focus a pass to reveal its inputs and outputs, or focus a resource to show only its connections.");
}


static bool drawPassMapResourceDetails(const render::PassMapResourceInfos& infos, const render::PassMapFrameGraph& graph, Resource resource,
	bool preview_active)
{
	if (resource == Resource::kNone)
	{
		return false;
	}

	const render::PassMapResourceAccess& access = graph.getAccess(resource);
	drawPassMapResourceInfo(resource, infos);
	if (ImGui::BeginTable("Resource access", 2, ImGuiTableFlags_SizingStretchSame))
	{
		ImGui::TableNextColumn();
		drawPassMapAccessList("Written by", access.writers, kNormalMetricColor);
		ImGui::TableNextColumn();
		drawPassMapAccessList("Read by", access.readers, kPassMapReaderColor);
		ImGui::EndTable();
	}
	if (preview_active)
	{
		ImGui::TextDisabled("Right-click here to return to Final");
		return ImGui::IsItemClicked(ImGuiMouseButton_Right);
	}
	return false;
}


static constexpr int kPassMapCurveSegments = 24;

struct PassMapArrow
{
	const PassMapLink* link;
	ImVec2 start;
	ImVec2 end;
	bool vertical;
	std::optional<ImVec4> highlight;
	std::array<ImVec2, 6> path{};
	int point_count = 0;
};


static float getPassMapArrowDistanceSquared(const PassMapArrow& arrow, ImVec2 point)
{
	const auto distance_squared = [point](ImVec2 closest) { return ImLengthSqr(ImVec2(closest.x - point.x, closest.y - point.y)); };
	if (arrow.point_count != 0)
	{
		float nearest = distance_squared(ImLineClosestPoint(arrow.path[0], arrow.path[1], point));
		for (int index = 2; index < arrow.point_count; ++index)
		{
			const ImVec2 closest = ImLineClosestPoint(arrow.path[index - 1], arrow.path[index], point);
			nearest = std::min(nearest, distance_squared(closest));
		}
		return nearest;
	}
	const float midpoint = (arrow.start.x + arrow.end.x) * 0.5f;
	const ImVec2 closest = arrow.vertical ? ImLineClosestPoint(arrow.start, arrow.end, point) :
		ImBezierCubicClosestPoint(arrow.start, ImVec2(midpoint, arrow.start.y), ImVec2(midpoint, arrow.end.y),
			arrow.end, point, kPassMapCurveSegments);
	return distance_squared(closest);
}


static bool isPassMapLinkPreviewActive(const PassMapLink& link, const render::IRenderer& renderer)
{
	const Resource resource_preview = renderer.getPassResourcePreview();
	if (resource_preview != Resource::kNone)
	{
		return std::ranges::find(link.resources, resource_preview) != link.resources.end();
	}
	const DebugView debug_view = renderer.getRenderSettings().debug_view;
	return debug_view != DebugView::kFinal && std::ranges::any_of(link.resources, [debug_view](Resource resource)
	{
		return getPassMapResource(resource).view == debug_view || (resource == Resource::kGBufferMaterial && debug_view == DebugView::kMetallic);
	});
}


static void handlePassMapResourceLinks(std::span<const PassMapArrow> arrows, const PassMapArrow* hovered,
	const render::PassMapResourceInfos& displayed_resources, render::IRenderer& renderer, PassMapFocus& focus, uint32_t& preview_link)
{
	const render::PassMapResourceInfos& live_resources = renderer.getPassMapResourceInfos();
	const auto select_resource = [&](const PassMapLink& link, Resource resource)
	{
		focus.setResource(resource);
		if (canPreviewPassMapResource(resource, live_resources))
		{
			showPassMapResource(renderer, resource);
			preview_link = link.getId();
		}
	};

	for (const PassMapArrow& arrow : arrows)
	{
		ImGui::PushID(static_cast<int>(arrow.link->getId()));
		if (&arrow == hovered)
		{
			const auto& resources = arrow.link->resources;
			const bool active_preview = preview_link == arrow.link->getId() && isPassMapLinkPreviewActive(*arrow.link, renderer);
			if (ImGui::BeginTooltip())
			{
				const PassControls* source = findPassMapPass(arrow.link->source);
				const PassControls* target = findPassMapPass(arrow.link->target);
				if (source && target)
				{
					ImGui::Text("%s -> %s", source->name, target->name);
					ImGui::Separator();
				}
				for (Resource resource : resources)
				{
					drawPassMapResourceInfo(resource, displayed_resources);
				}
				ImGui::Separator();
				const char* hint = "Click to choose a resource";
				if (resources.size() == 1)
				{
					hint = canPreviewPassMapResource(resources.front(), live_resources) ?
						"Click to focus and open Debug View" : "Click to focus resource";
				}
				ImGui::TextDisabled("%s", hint);
				if (active_preview)
				{
					ImGui::TextDisabled("Right-click to return to Final");
				}
				ImGui::EndTooltip();
			}
			if (active_preview && !ImGui::IsAnyItemActive() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
			{
				renderer.setDebugView(DebugView::kFinal);
				preview_link = 0;
			}
			else if (!ImGui::IsAnyItemActive() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
			{
				if (resources.size() == 1)
				{
					select_resource(*arrow.link, resources.front());
				}
				else
				{
					ImGui::OpenPopup("Link resources");
				}
			}
		}
		if (ImGui::BeginPopup("Link resources"))
		{
			for (Resource resource : arrow.link->resources)
			{
				const char* name = resource == Resource::kGBufferMaterial ? "G-buffer roughness" : getPassMapResource(resource).name;
				if (ImGui::MenuItem(name))
				{
					select_resource(*arrow.link, resource);
				}
				if (resource == Resource::kGBufferMaterial && ImGui::MenuItem("G-buffer metallic"))
				{
					focus.setResource(resource);
					renderer.setDebugView(DebugView::kMetallic);
					preview_link = arrow.link->getId();
				}
			}
			ImGui::EndPopup();
		}
		ImGui::PopID();
	}
}


static void drawPassMapLink(ImDrawList& draw_list, const PassMapArrow& arrow, ImU32 color, float scale)
{
	const ImVec2 start = arrow.start;
	const ImVec2 end = arrow.end;
	if (arrow.point_count != 0)
	{
		draw_list.AddPolyline(arrow.path.data(), arrow.point_count, color, ImDrawFlags_None, 1.5f * scale);
		const float incoming_x = arrow.path[arrow.point_count - 2].x;
		const float arrow_base_x = end.x + (incoming_x > end.x ? 5.0f : -5.0f) * scale;
		draw_list.AddTriangleFilled(end, ImVec2(arrow_base_x, end.y - 3.0f * scale), ImVec2(arrow_base_x, end.y + 3.0f * scale), color);
		return;
	}
	if (arrow.vertical)
	{
		draw_list.AddLine(start, end, color, 1.5f * scale);
		draw_list.AddTriangleFilled(end, ImVec2(end.x - 4.0f * scale, end.y - 6.0f * scale),
			ImVec2(end.x + 4.0f * scale, end.y - 6.0f * scale), color);
		return;
	}

	const float midpoint = (start.x + end.x) * 0.5f;
	draw_list.AddBezierCubic(start, ImVec2(midpoint, start.y), ImVec2(midpoint, end.y), end, color, 1.5f * scale, kPassMapCurveSegments);
	draw_list.AddTriangleFilled(end, ImVec2(end.x - 6.0f * scale, end.y - 4.0f * scale),
		ImVec2(end.x - 6.0f * scale, end.y + 4.0f * scale), color);
}


struct PassMapCanvasLayout
{
	float scale = ImGui::GetFontSize() / 13.0f;
	float width = 180.0f * scale;
	float height = 2.0f * ImGui::GetFrameHeight() + ImGui::GetTextLineHeight() + 7.0f * scale;
	float column_stride = width + 36.0f * scale;
	float row_stride = height + 15.0f * scale;
	float header_height = ImGui::GetTextLineHeightWithSpacing() + 8.0f * scale;
	float method_control_height = 0.0f;

	ImVec2 getNodePosition(const PassMapNode& node) const
	{
		float offset = node.row > 0 ? method_control_height : 0.0f;
		if (node.pass == Pass::kPointLightCulling)
		{
			offset += method_control_height;
		}
		return ImVec2(node.column * column_stride, header_height + node.row * row_stride + offset);
	}

	float getNodeHeight(const PassMapNode& node) const
	{
		if (node.linked_tab != EPassMapTab::kNone)
		{
			return 34.0f * scale;
		}
		const bool has_method_picker = node.pass == Pass::kGlobalIllumination || node.pass == Pass::kSsao;
		return height + (has_method_picker ? method_control_height : 0.0f);
	}
};


static void updatePassMapCanvasView(PassMapCanvasView& view, const PassMapCanvasLayout& layout, std::span<const PassMapNode> nodes,
	size_t column_count, const ImVec2& anchor, const ImVec2& canvas_size)
{
	const PassMapCanvasView previous = view;
	if (view.fit_pending)
	{
		const PassMapNode& last = *std::ranges::max_element(nodes, {}, &PassMapNode::row);
		const float graph_width = static_cast<float>(column_count - 1) * layout.column_stride + layout.width + kPassMapBypassMargin * layout.scale;
		const ImVec2 graph_size(graph_width, layout.getNodePosition(last).y + std::max(layout.height, layout.getNodeHeight(last)));
		const float padding = 10.0f * layout.scale;
		const float fit_zoom = std::min((canvas_size.x - 2.0f * padding) / graph_size.x, (canvas_size.y - 2.0f * padding) / graph_size.y);
		view.zoom = std::clamp(fit_zoom, kPassMapMinimumZoom, kPassMapMaximumZoom);
		view.offset_x = (canvas_size.x - graph_size.x * view.zoom) * 0.5f;
		view.offset_y = (canvas_size.y - graph_size.y * view.zoom) * 0.5f;
		view.fit_pending = false;
	}
	const bool hovered = ImGui::IsWindowHovered();
	const ImGuiIO& io = ImGui::GetIO();
	view.dragging &= ImGui::IsMouseDown(ImGuiMouseButton_Middle);
	if (view.dragging)
	{
		view.offset_x += io.MouseDelta.x;
		view.offset_y += io.MouseDelta.y;
	}
	else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
	{
		view.dragging = true;
	}
	else if (hovered && !ImGui::IsAnyItemActive() && io.MouseWheel != 0.0f)
	{
		const float zoom = std::clamp(view.zoom * std::exp2(io.MouseWheel * 0.22f), kPassMapMinimumZoom, kPassMapMaximumZoom);
		const ImVec2 mouse = ImGui::GetMousePos();
		const float x = mouse.x - anchor.x;
		const float y = mouse.y - anchor.y;
		const float ratio = zoom / view.zoom;
		view.offset_x = x - (x - view.offset_x) * ratio;
		view.offset_y = y - (y - view.offset_y) * ratio;
		view.zoom = zoom;
	}
	if (view.dragging)
	{
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
	}
	if (view.zoom != previous.zoom || view.offset_x != previous.offset_x || view.offset_y != previous.offset_y)
	{
		ImGui::MarkIniSettingsDirty();
	}
}


static constexpr ImVec4 kPassMapCanvasBackground(0.058f, 0.071f, 0.082f, 1.0f);
static constexpr ImU32 kPassMapGridColor = IM_COL32(141, 160, 177, 14);


static void drawPassMapGrid(ImDrawList& draw_list, const ImVec2& origin, float scale)
{
	float spacing = 32.0f * scale;
	// Keep the grid readable when zooming out by drawing every other line.
	while (spacing < 18.0f)
	{
		spacing *= 2.0f;
	}

	const ImVec2 minimum = draw_list.GetClipRectMin();
	const ImVec2 maximum = draw_list.GetClipRectMax();
	const auto first_grid_line = [spacing](float edge, float grid_origin)
	{
		const float offset = std::fmod(grid_origin - edge, spacing);
		return edge + (offset < 0.0f ? offset + spacing : offset);
	};
	for (float x = first_grid_line(minimum.x, origin.x); x < maximum.x; x += spacing)
	{
		draw_list.AddLine(ImVec2(x, minimum.y), ImVec2(x, maximum.y), kPassMapGridColor);
	}
	for (float y = first_grid_line(minimum.y, origin.y); y < maximum.y; y += spacing)
	{
		draw_list.AddLine(ImVec2(minimum.x, y), ImVec2(maximum.x, y), kPassMapGridColor);
	}
}


static const PassControls* drawPassMapCanvas(const char* id, std::span<const char* const> columns, std::span<const PassMapNode> nodes,
	std::span<const PassMapLink> links, RenderPassSettings& settings, const render::RenderPassFrameStatus& statuses,
	const render::PassMapResourceInfos& resources, const PassMapGpuTimings& gpu_timings, render::IRenderer& renderer, PassMapFocus& focus,
	const render::PassMapFrameGraph& graph, const PassMapDependencies& dependencies, PassMask visible_passes, std::optional<float> max_gpu_time,
	bool show_average,
	PassMapNavigation& navigation, EPassMapTab tab, ImFont* title_font, bool& changed)
{
	const PassControls* selection = nullptr;
	PassMapCanvasView& view = navigation.getView(tab);
	constexpr ImGuiWindowFlags kCanvasFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	ImGui::PushStyleColor(ImGuiCol_ChildBg, kPassMapCanvasBackground);
	const bool canvas_visible = ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders, kCanvasFlags);
	ImGui::PopStyleColor();
	if (canvas_visible)
	{
		PassMapCanvasLayout layout;
		if (tab == EPassMapTab::kFrame)
		{
			layout.method_control_height = ImGui::GetFrameHeight() + 3.0f * layout.scale;
		}
		const ImVec2 anchor = ImGui::GetCursorScreenPos();
		const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
		updatePassMapCanvasView(view, layout, nodes, columns.size(), anchor, canvas_size);
		const float scale = layout.scale * view.zoom;
		const float width = layout.width * view.zoom;
		const auto node_height = [&](const PassMapNode& node) { return layout.getNodeHeight(node) * view.zoom; };
		const ImVec2 origin(anchor.x + view.offset_x, anchor.y + view.offset_y);
		const auto position = [&](const PassMapNode& node)
		{
			const ImVec2 local = layout.getNodePosition(node);
			return ImVec2(origin.x + local.x * view.zoom, origin.y + local.y * view.zoom);
		};

		const ImGuiStyle& style = ImGui::GetStyle();
		const auto scaled = [&](const ImVec2& value) { return ImVec2(value.x * view.zoom, value.y * view.zoom); };
		std::optional<render::ImGuiFontScope> canvas_font(std::in_place, view.zoom);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, scaled(style.FramePadding));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, scaled(style.ItemSpacing));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, scaled(style.ItemInnerSpacing));

		ImDrawList& draw_list = *ImGui::GetWindowDrawList();
		drawPassMapGrid(draw_list, origin, scale);
		for (size_t index = 0; index < columns.size(); ++index)
		{
			const ImVec2 header(origin.x + static_cast<float>(index) * layout.column_stride * view.zoom, origin.y);
			draw_list.AddText(header, ImGui::GetColorU32(kNormalMetricColor), columns[index]);
		}
		const PassControls* focused_pass = findPassMapPass(focus.pass);
		const render::PassMapResourceAccess* focused_resource = focus.resource == Resource::kNone ? nullptr : &graph.getAccess(focus.resource);
		const bool focus_active = focus.isActive();
		std::vector<PassMapArrow> arrows;
		arrows.reserve(links.size());
		const ImVec2 mouse = ImGui::GetMousePos();
		const bool can_point_at_link = !view.dragging && ImGui::IsWindowHovered() && !std::ranges::any_of(nodes, [&](const PassMapNode& node)
		{
			const ImVec2 top_left = position(node);
			return (visible_passes & passMask(node.pass)) != 0 &&
				ImRect(top_left, ImVec2(top_left.x + width, top_left.y + node_height(node))).Contains(mouse);
		});
		const PassMapArrow* hovered = nullptr;
		float hover_distance_squared = 36.0f * scale * scale;
		for (const PassMapLink& link : links)
		{
			const bool preview = navigation.preview_link == link.getId() && isPassMapLinkPreviewActive(link, renderer);
			const PassMask endpoints = passMask(link.source) | passMask(link.target);
			if ((visible_passes & endpoints) != endpoints || (!preview && !isPassMapLinkVisible(link, focus.resource)))
			{
				continue;
			}
			const auto source = std::ranges::find(nodes, link.source, &PassMapNode::pass);
			const auto target = std::ranges::find(nodes, link.target, &PassMapNode::pass);
			if (source == nodes.end() || target == nodes.end())
			{
				continue;
			}

			const ImVec2 from = position(*source);
			const ImVec2 to = position(*target);
			const bool vertical = source->column == target->column;
			const float source_height = node_height(*source);
			const float target_height = node_height(*target);
			const float column_gap = (layout.column_stride - layout.width) * view.zoom;
			const auto occupies_span = [&](const PassMapNode& node)
			{
				if ((visible_passes & passMask(node.pass)) == 0)
				{
					return false;
				}
				if (vertical)
				{
					return node.column == source->column && source->row < node.row && node.row < target->row;
				}
				return source->column < node.column && node.column < target->column &&
					std::min(source->row, target->row) <= node.row && node.row <= std::max(source->row, target->row);
			};
			const bool bypass_cards = std::ranges::any_of(nodes, occupies_span);
			ImVec2 start = vertical ? ImVec2(from.x + width * 0.5f, from.y + source_height) :
				ImVec2(from.x + width, from.y + source_height * 0.5f);
			ImVec2 end = vertical ? ImVec2(to.x + width * 0.5f, to.y) : ImVec2(to.x, to.y + target_height * 0.5f);
			std::optional<float> bend_x;
			const unsigned deferred_slot = link.target == Pass::kDeferredLighting ? getDeferredInputSlot(link.source) : 0;
			if (deferred_slot != 0)
			{
				const float slot = static_cast<float>(deferred_slot) / (kDeferredLightingInputCount + 1);
				start.y = from.y + source_height * 0.65f;
				end.y = to.y + target_height * slot;
				bend_x = to.x - column_gap * slot;
			}
			else if (link.target == Pass::kReflectionComposite && (link.source == Pass::kSsr || link.source == Pass::kSoftwareSpecular))
			{
				end.y = to.y + target_height * (link.source == Pass::kSsr ? 0.35f : 0.65f);
			}
			else if (vertical && bypass_cards)
			{
				// Route around the cards for the stages bypassed by this connection.
				start = ImVec2(from.x + width, from.y + source_height * 0.5f);
				end = ImVec2(to.x + width, to.y + target_height * 0.5f);
				bend_x = start.x + kPassMapBypassMargin * scale;
			}
			const auto highlight = preview ? std::optional{ kElevatedMetricColor } : getPassMapLinkColor(link, focus.resource);
			PassMapArrow& arrow = arrows.emplace_back(PassMapArrow{ &link, start, end, vertical, highlight });
			if (!vertical && bypass_cards)
			{
				// Keep long links in a gap between rows and clear of the column headings.
				const float row_gap = (layout.row_stride - layout.height) * view.zoom;
				const float lane = 0.35f + 0.15f * (source->row % 3);
				const float lane_y = target->row == 0 ? to.y + node_height(*target) + row_gap * lane : to.y - row_gap * lane;
				const float exit_x = start.x + column_gap * lane;
				const float entry_x = bend_x.value_or(end.x - column_gap * 0.5f);
				arrow.path = { start, ImVec2(exit_x, start.y), ImVec2(exit_x, lane_y), ImVec2(entry_x, lane_y), ImVec2(entry_x, end.y), end };
				arrow.point_count = 6;
			}
			else if (bend_x)
			{
				arrow.path = { start, ImVec2(*bend_x, start.y), ImVec2(*bend_x, end.y), end };
				arrow.point_count = 4;
			}
			if (can_point_at_link)
			{
				const float distance_squared = getPassMapArrowDistanceSquared(arrow, mouse);
				if (distance_squared < hover_distance_squared)
				{
					hovered = &arrow;
					hover_distance_squared = distance_squared;
				}
			}
		}

		for (const PassMapArrow& arrow : arrows)
		{
			if (!arrow.highlight)
			{
				const ImU32 color = focus_active ? IM_COL32(64, 73, 78, 102) : IM_COL32(91, 150, 141, 220);
				drawPassMapLink(draw_list, arrow, color, scale);
			}
		}
		for (const PassMapArrow& arrow : arrows)
		{
			if (arrow.highlight)
			{
				drawPassMapLink(draw_list, arrow, ImGui::GetColorU32(*arrow.highlight), scale);
			}
		}
		if (hovered)
		{
			ImVec4 color = hovered->highlight.value_or(kNormalMetricColor);
			color.w *= !focus_active || hovered->highlight ? 1.0f : 0.48f;
			drawPassMapLink(draw_list, *hovered, ImGui::GetColorU32(color), scale);
		}

		for (const PassMapNode& node : nodes)
		{
			const PassControls* pass = findPassMapPass(node.pass);
			if (!pass || (visible_passes & passMask(node.pass)) == 0)
			{
				continue;
			}

			const ImVec2 minimum = position(node);
			const float height = node_height(node);
			const ImVec2 maximum(minimum.x + width, minimum.y + height);
			if (!ImGui::IsRectVisible(minimum, maximum))
			{
				continue;
			}
			if (node.linked_tab != EPassMapTab::kNone)
			{
				const auto color = getPassMapDependencyColor(passMask(pass->pass), dependencies);
				ImGui::SetCursorScreenPos(minimum);
				ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, scale);
				ImGui::PushStyleColor(ImGuiCol_Border, color.value_or(kNormalMetricColor));
				if (ImGui::Button(node.label, ImVec2(width, height)))
				{
					navigation.requested_tab = node.linked_tab;
				}
				ImGui::SetItemTooltip("Go to the %s tab.", kPassMapTabNames[static_cast<size_t>(node.linked_tab)].data());
				ImGui::PopStyleColor();
				ImGui::PopStyleVar();
				continue;
			}
			const bool gi_group = pass->pass == Pass::kGlobalIllumination;
			const bool ao_pass = pass->pass == Pass::kSsao;
			const bool gi_child = isGiPass(pass->pass);
			using State = render::ERenderPassStatus;
			const State state = statuses.get(pass->pass);
			const bool scheduled = wasPassScheduled(state);
			const bool enabled = pass->enabled ? settings.*pass->enabled && (!gi_child || settings.global_illumination) : scheduled;
			const bool selected = focused_pass == pass;
			const PassMask mask = passMask(pass->pass) | (gi_group ? kGiPasses : 0);
			const bool writes = focused_resource && (focused_resource->writers & mask) != 0;
			const bool reads = focused_resource && (focused_resource->readers & mask) != 0;
			const auto dependency_color = getPassMapDependencyColor(passMask(pass->pass), dependencies);
			const bool on_resource_link = focused_resource && std::ranges::any_of(arrows, [&pass](const PassMapArrow& arrow)
			{
				return arrow.highlight && (arrow.link->source == pass->pass || arrow.link->target == pass->pass);
			});
			const bool dimmed = focus_active && !selected && !writes && !reads && !on_resource_link && !dependency_color;
			const PassMapGpuTiming& timing = gpu_timings[static_cast<size_t>(pass->pass)];
			const float milliseconds = getPassMapGpuMilliseconds(timing, show_average);
			const bool has_gpu_time = hasPassMapGpuTime(timing, milliseconds) && (show_average || scheduled);
			const auto gpu_color = max_gpu_time && has_gpu_time && scheduled
				? std::optional{ getPassMapGpuLoadColor(milliseconds, *max_gpu_time) } : std::nullopt;
			ImU32 background = dimmed ? IM_COL32(24, 29, 32, 255) :
				(enabled ? IM_COL32(25, 43, 46, 255) : IM_COL32(27, 31, 35, 255));
			if (gpu_color)
			{
				const float tint = dimmed ? 0.08f : 0.22f;
				background = ImGui::ColorConvertFloat4ToU32(ImLerp(ImGui::ColorConvertU32ToFloat4(background), *gpu_color, tint));
			}
			ImU32 border = dimmed ? IM_COL32(45, 53, 57, 255) :
				(enabled ? IM_COL32(77, 130, 120, 255) : IM_COL32(63, 71, 76, 255));
			if (selected || writes || reads)
			{
				const ImVec4 color = writes && reads ? kPassMapReadWriteColor : (reads ? kPassMapReaderColor : kNormalMetricColor);
				border = ImGui::GetColorU32(color);
			}
			else if (dependency_color)
			{
				border = ImGui::GetColorU32(*dependency_color);
			}
			draw_list.AddRectFilled(minimum, maximum, background, 5.0f * scale);
			const float border_width = selected || writes || reads ? 2.0f : (dependency_color ? 1.5f : 1.0f);
			draw_list.AddRect(minimum, maximum, border, 5.0f * scale, 0, border_width * scale);
			if (gpu_color)
			{
				const ImVec2 mark_min(minimum.x + 2.0f * scale, minimum.y + 6.0f * scale);
				const ImVec2 mark_max(minimum.x + 5.0f * scale, maximum.y - 6.0f * scale);
				ImVec4 marker_color = *gpu_color;
				marker_color.w *= dimmed ? 0.52f : 1.0f;
				draw_list.AddRectFilled(mark_min, mark_max, ImGui::GetColorU32(marker_color), 1.0f * scale);
			}

			ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (dimmed ? 0.52f : 1.0f));
			ImGui::PushID(pass->name);
			const float padding = 8.0f * scale;
			ImGui::SetCursorScreenPos(ImVec2(minimum.x + padding, minimum.y + 4.0f * scale));
			{
				const render::ImGuiFontScope title(1.0f, title_font);
				ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(enabled ? ImGuiCol_Text : ImGuiCol_TextDisabled));
				if (ImGui::Selectable(node.label ? node.label : pass->name, selected, 0, ImVec2(width - 2.0f * padding, ImGui::GetTextLineHeight())))
				{
					focus.setPass(pass->pass);
				}
				ImGui::PopStyleColor();
			}
			const char* access = writes && reads ? "\nReads and writes the focused resource." : (writes ? "\nWrites the focused resource." :
				(reads ? "\nReads the focused resource." : ""));
			ImGui::SetItemTooltip("%s\nLeft-click to focus. Right-click to clear focus.%s", pass->name, access);
			ImGui::SetCursorScreenPos(ImVec2(minimum.x + padding, minimum.y + ImGui::GetFrameHeight() + 3.0f * scale));
			if (pass->enabled && !gi_child)
			{
				changed |= drawPassEnabled("Enabled", *pass, settings);
				ImGui::SameLine();
			}
			if (ImGui::SmallButton(pass->enabled ? "Settings" : "Profile"))
			{
				selection = gi_child ? findPassMapPass(Pass::kGlobalIllumination) : pass;
			}
			ImGui::SetItemTooltip(pass->enabled ? "Open Settings / Profile for %s." : "Open Profile for %s.",
				gi_child ? "Indirect Diffuse" : pass->name);
			if (gi_group)
			{
				ImGui::SameLine();
				if (ImGui::SmallButton(navigation.gi_expanded ? "-##GiPasses" : "+##GiPasses"))
				{
					navigation.gi_expanded = !navigation.gi_expanded;
					if (!navigation.gi_expanded && isGiPass(focus.pass))
					{
						focus.setPass(Pass::kGlobalIllumination);
					}
					ImGui::MarkIniSettingsDirty();
				}
				ImGui::SetItemTooltip(navigation.gi_expanded ? "Collapse GI passes" : "Expand GI passes");
			}

			const char* timing_prefix = show_average ? "AVG" : "GPU";
			char timing_label[64];
			if (has_gpu_time)
			{
				std::snprintf(timing_label, sizeof(timing_label), "%s %.3f ms", timing_prefix, milliseconds);
				if (ImGui::CalcTextSize(timing_label).x > (width - 2.0f * padding) * 0.6f)
				{
					std::snprintf(timing_label, sizeof(timing_label), "%s %.3g ms", timing_prefix, milliseconds);
				}
			}
			else
			{
				std::snprintf(timing_label, sizeof(timing_label), "%s --", timing_prefix);
			}

			float metrics_y = minimum.y + 2.0f * ImGui::GetFrameHeight() + 3.0f * scale;
			const float left_x = minimum.x + padding;
			if (gi_group || ao_pass)
			{
				ImGui::SetCursorScreenPos(ImVec2(left_x, metrics_y));
				ImGui::SetNextItemWidth(width - 2.0f * padding);
				if (ao_pass)
				{
					drawAoMethodPicker("##AOMode", renderer);
				}
				else if (drawGiMethodPicker("##GIMode", renderer, settings, true))
				{
					changed = true;
					if (renderer.getPassResourcePreview() == Resource::kNone && renderer.getRenderSettings().debug_view == DebugView::kFinal)
					{
						navigation.preview_link = 0;
					}
				}
				metrics_y += layout.method_control_height * view.zoom;
			}
			const float timing_x = std::max(left_x, maximum.x - padding - ImGui::CalcTextSize(timing_label).x);
			const float status_right = std::max(left_x, timing_x - 8.0f * scale);
			const float text_height = ImGui::GetTextLineHeight();
			const ImVec2 status_start(left_x, metrics_y);
			const ImVec2 status_end(status_right, metrics_y + text_height);
			const bool has_skip_reason = !scheduled && state != State::kDisabled && state != State::kPending;
			const ImVec4 status_color = scheduled ? kNormalMetricColor :
				(has_skip_reason ? kElevatedMetricColor : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
			const char* status_label = getPassStatusLabel(state);
			const char* active_method = nullptr;
			if (gi_group && scheduled)
			{
				active_method = getGiMethodLabel(statuses.gi_method);
				status_label = statuses.gi_method == getConfiguredGiMethod(settings) ? "Running" : getGiMethodLabel(statuses.gi_method, true);
			}
			else if (ao_pass && scheduled)
			{
				active_method = getAoMethodLabel(statuses.ao_method);
				status_label = statuses.ao_method == renderer.getRenderSettings().ambient_occlusion ? "Running" : active_method;
			}
			ImGui::SetCursorScreenPos(status_start);
			ImGui::Dummy(ImVec2(status_right - left_x, text_height));
			ImGui::PushStyleColor(ImGuiCol_Text, status_color);
			ImGui::RenderTextEllipsis(&draw_list, status_start, status_end, status_right, status_right, status_label, nullptr, nullptr);
			ImGui::PopStyleColor();
			ImGui::SetItemTooltip(has_skip_reason ? "Skipped: %s" : "Frame status: %s", active_method ? active_method : status_label);

			ImGui::SetCursorScreenPos(ImVec2(timing_x, metrics_y));
			if (has_gpu_time)
			{
				ImGui::TextUnformatted(timing_label);
				const char* tooltip = show_average ? "Average GPU time across %u scope(s)." : "Latest GPU sample at freeze (%u scope(s)).";
				ImGui::SetItemTooltip(tooltip, timing.sample_count);
			}
			else
			{
				ImGui::TextDisabled("%s", timing_label);
				ImGui::SetItemTooltip("No GPU timing sample available.");
			}
			if (!view.dragging && ImGui::IsWindowHovered() && ImRect(minimum, maximum).Contains(mouse))
			{
				if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
				{
					focus = {};
				}
				else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive())
				{
					focus.setPass(pass->pass);
				}
			}
			ImGui::PopID();
			ImGui::PopStyleVar();
		}

		ImGui::PopStyleVar(3);
		canvas_font.reset();
		handlePassMapResourceLinks(arrows, hovered, resources, renderer, focus, navigation.preview_link);
		ImGui::SetCursorScreenPos(anchor);
		ImGui::Dummy(canvas_size);
	}
	ImGui::EndChild();
	return selection;
}


static void drawPassMapToolbar(PassMapNavigation& navigation, PassMapFocus& focus, PassMapFrameState& frame,
	const render::RenderPassFrameStatus& live_statuses, const render::PassMapResourceInfos& live_resources,
	const render::PassMapFrameGraph& live_graph)
{
	const float scale = ImGui::GetFontSize() / 13.0f;
	const float status_width = 106.0f * scale;
	const float focus_width = 168.0f * scale;
	const ImGuiStyle& style = ImGui::GetStyle();
	const float freeze_width = std::max(ImGui::CalcTextSize("Freeze Frame").x, ImGui::CalcTextSize("Resume Live").x);
	const float toolbar_width = ImGui::CalcTextSize("Fit to View").x + ImGui::CalcTextSize("250%").x + freeze_width +
		ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + ImGui::CalcTextSize("GPU load").x + status_width + focus_width +
		4.0f * style.FramePadding.x + 5.0f * style.ItemSpacing.x;
	const bool scroll_toolbar = ImGui::GetContentRegionAvail().x < toolbar_width;
	constexpr ImGuiWindowFlags kToolbarFlags = ImGuiWindowFlags_AlwaysHorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	const float toolbar_height = ImGui::GetFrameHeight() + style.ScrollbarSize;
	if (!scroll_toolbar || ImGui::BeginChild("Pass Map Toolbar", ImVec2(0.0f, toolbar_height), ImGuiChildFlags_None, kToolbarFlags))
	{
		PassMapCanvasView& active_view = navigation.getView(navigation.active_tab);
		if (ImGui::Button("Fit to View"))
		{
			active_view.fit_pending = true;
		}
		ImGui::SetItemTooltip("Scroll to zoom. Drag with the middle mouse button to pan.");
		ImGui::SameLine();
		ImGui::TextDisabled("%.0f%%", active_view.zoom * 100.0f);

		ImGui::SameLine();
		const ImVec4 freeze_color = frame.frozen ? kElevatedMetricColor : ImGui::GetStyleColorVec4(ImGuiCol_Text);
		ImGui::PushStyleColor(ImGuiCol_Text, freeze_color);
		if (ImGui::Button(frame.frozen ? "Resume Live###FreezeFrame" : "Freeze Frame###FreezeFrame"))
		{
			if (frame.frozen)
			{
				frame.frozen.reset();
			}
			else
			{
				frame.frozen = PassMapFrameSnapshot{ live_statuses, live_resources, live_graph, frame.gpu_timings };
			}
		}
		ImGui::PopStyleColor();
		ImGui::SetItemTooltip("Freeze pass statuses, connections, resource parameters, and GPU timings. Debug View shows live rendering.");

		ImGui::SameLine();
		int selected = static_cast<int>(navigation.status_filter);
		ImGui::SetNextItemWidth(status_width);
		if (ImGui::Combo("##PassStatus", &selected, "All passes\0Executed\0Skipped\0"))
		{
			navigation.status_filter = static_cast<EPassMapStatusFilter>(selected);
			ImGui::MarkIniSettingsDirty();
		}
		ImGui::SetItemTooltip("Filter cards and links by the displayed frame status.");

		ImGui::SameLine();
		if (ImGui::Checkbox("GPU load", &navigation.color_gpu_load))
		{
			ImGui::MarkIniSettingsDirty();
		}
		ImGui::SetItemTooltip("Color passes by the displayed GPU time across both tabs. Blue is low, amber is medium, and red is high.");
		ImGui::SameLine();
		drawPassMapFocusControls(focus, navigation.dependency_mode, focus_width);
	}
	if (scroll_toolbar)
	{
		ImGui::EndChild();
	}
}


static const PassControls* drawPassMap(render::IRenderer& renderer, bool& open, bool& pinned, PassMapFrameState& frame,
	PassMapFocus& focus, PassMapNavigation& navigation, ImFont* title_font)
{
	const PassControls* selection = nullptr;
	const ImVec2 viewport_size = ImGui::GetMainViewport()->WorkSize;
	ImGui::SetNextWindowSize(ImVec2(std::min(1120.0f, viewport_size.x * 0.94f), std::min(740.0f, viewport_size.y * 0.92f)), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowBgAlpha(0.98f);
	if (beginPinnableWindow("Pass Map", open, pinned))
	{
		RenderPassSettings settings = renderer.getRenderSettings().passes;
		const render::RenderPassFrameStatus& live_statuses = renderer.getPassFrameStatus();
		const render::PassMapResourceInfos& live_resources = renderer.getPassMapResourceInfos();
		bool changed = false;
		const render::PassMapFrameGraph& live_graph = renderer.getPassMapFrameGraph();
		if (renderer.getPassResourcePreview() == Resource::kNone && renderer.getRenderSettings().debug_view == DebugView::kFinal)
		{
			navigation.preview_link = 0;
		}
		drawPassMapToolbar(navigation, focus, frame, live_statuses, live_resources, live_graph);
		const render::RenderPassFrameStatus& statuses = frame.frozen ? frame.frozen->statuses : live_statuses;
		const render::PassMapResourceInfos& resources = frame.frozen ? frame.frozen->resources : live_resources;
		PassMapGpuTimings gpu_timings = frame.frozen ? frame.frozen->gpu_timings : frame.gpu_timings;
		gpu_timings[static_cast<size_t>(Pass::kGlobalIllumination)] = getGiGpuTiming(statuses, gpu_timings);
		const bool show_average = !frame.frozen;
		const auto max_gpu_time = navigation.color_gpu_load && navigation.status_filter != EPassMapStatusFilter::kSkipped
			? getPassMapMaxGpuTime(statuses, gpu_timings, show_average) : std::nullopt;
		const render::PassMapFrameGraph& graph = frame.frozen ? frame.frozen->graph : live_graph;
		if (drawPassMapResourceDetails(resources, graph, focus.resource, navigation.preview_link != 0))
		{
			renderer.setDebugView(DebugView::kFinal);
			navigation.preview_link = 0;
		}

		const auto connections = graph.getConnections();
		const PassMapDependencies dependencies = getPassMapDependencies(connections, focus.pass, navigation.dependency_mode);
		const PassMask visible_passes = getPassMapVisiblePasses(statuses, navigation.status_filter) &
			(navigation.gi_expanded ? ~PassMask{ 0 } : ~kGiPasses);
		if (ImGui::BeginTabBar("Pass Map Views"))
		{
			const auto draw_tab = [&](EPassMapTab tab, const char* label, const char* canvas, std::span<const char* const> columns,
				std::span<const PassMapNode> nodes)
			{
				const ImGuiTabItemFlags flags = navigation.requested_tab == tab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
				const PassMask related_passes = focus.pass == Pass::kCount ? 0 :
					(dependencies.upstream | dependencies.downstream) & ~passMask(focus.pass) & visible_passes;
				const auto count = std::ranges::count_if(nodes, [related_passes](const PassMapNode& node)
				{
					return (related_passes & passMask(node.pass)) != 0;
				});
				const std::string tab_label = count != 0 ? std::format("{} ({})###{}", label, count, label) : std::format("{}###{}", label, label);
				if (ImGui::BeginTabItem(tab_label.c_str(), nullptr, flags))
				{
					if (navigation.requested_tab == tab)
					{
						navigation.requested_tab = EPassMapTab::kNone;
					}
					if (navigation.requested_tab == EPassMapTab::kNone && navigation.active_tab != tab)
					{
						navigation.active_tab = tab;
						ImGui::MarkIniSettingsDirty();
					}
					const bool has_visible_passes = std::ranges::any_of(nodes, [visible_passes](const PassMapNode& node)
					{
						return (visible_passes & passMask(node.pass)) != 0;
					});
					if (has_visible_passes)
					{
						const PassMask canvas_passes = visible_passes | passMask(Pass::kPostprocess);
						const auto links = getPassMapLinks(connections, tab, dependencies, focus.pass, canvas_passes, navigation.gi_expanded);
						selection = drawPassMapCanvas(canvas, columns, nodes, links, settings, statuses, resources, gpu_timings, renderer,
							focus, graph, dependencies, canvas_passes, max_gpu_time, show_average, navigation, tab, title_font, changed);
					}
					else
					{
						ImGui::TextDisabled("No passes match this filter.");
					}
					ImGui::EndTabItem();
				}
			};
			draw_tab(EPassMapTab::kFrame, "Frame", "Frame Passes", kFrameMapColumns, kFrameMapNodes);
			draw_tab(EPassMapTab::kPostprocess, "Postprocess", "Postprocess Passes", kPostprocessMapColumns, kPostprocessMapNodes);
			ImGui::EndTabBar();
		}
		if (changed)
		{
			renderer.setPassSettings(settings);
		}
	}
	ImGui::End();
	return selection;
}


static bool drawSsgiTraceMethod(render::RenderPassSettings& settings)
{
	int method = static_cast<int>(settings.ssgi_trace_method);
	const bool changed = ImGui::Combo("Screen trace method", &method, "Linear\0AMD FidelityFX SSSR\0");
	if (changed)
	{
		settings.ssgi_trace_method = static_cast<render::ESsgiTraceMethod>(method);
		settings.ssgi_max_trace_distance = std::min(settings.ssgi_max_trace_distance,
			render::getSsgiMaxTraceDistance(settings.ssgi_trace_method));
	}
	ImGui::SetItemTooltip("FidelityFX uses hierarchical depth traversal and supports longer screen-space rays.");
	return changed;
}


static bool drawScreenSpaceNoisePattern(render::EScreenSpaceNoisePattern& pattern)
{
	int selected = static_cast<int>(pattern);
	if (!ImGui::Combo("Noise pattern", &selected, "IGN\0" "2D Blue Noise\0"))
	{
		return false;
	}
	pattern = static_cast<render::EScreenSpaceNoisePattern>(selected);
	return true;
}


static bool drawSampleCount(const char* label, uint32_t& count, std::span<const uint32_t> options)
{
	char preview[16];
	std::snprintf(preview, sizeof(preview), "%u", count);
	if (!ImGui::BeginCombo(label, count == 0 ? "Auto" : preview))
	{
		return false;
	}

	bool changed = false;
	for (const uint32_t option : options)
	{
		char option_label[16];
		std::snprintf(option_label, sizeof(option_label), "%u", option);
		const bool selected = option == count;
		if (ImGui::Selectable(option == 0 ? "Auto" : option_label, selected) && !selected)
		{
			count = option;
			changed = true;
		}
		if (selected)
		{
			ImGui::SetItemDefaultFocus();
		}
	}
	ImGui::EndCombo();
	return changed;
}


// Median GPU zone times over 24 steady frames in Sponza, with one ray per pixel and one diffuse bounce.
// Each measurement changes one quality setting from the High / Full baseline.
static constexpr float kRayTracingReferenceMs = 74.624f;

static void drawRelativeGpuTime(const char* label, float time_ms, float reference_ms)
{
	const float ratio = time_ms / reference_ms;
	ImGui::Text("%s  %+.1f%% GPU time (%.2fx speed)", label, 100.0f * (ratio - 1.0f), 1.0f / ratio);
}

static void drawRayTracingBenchmark(float ray_ms, const char* baseline_label)
{
	ImGui::Separator();
	drawRelativeGpuTime("Indirect lighting", ray_ms, kRayTracingReferenceMs);
	ImGui::TextDisabled("Relative to %s (Sponza / 1080p / SSR off)", baseline_label);
	ImGui::TextDisabled("Measured on RTX 3070 Ti Laptop. Savings vary by scene.");
}


static bool drawRayTracingGeometryLod(RenderPassSettings& settings)
{
	constexpr std::array kLabels = { "High (LOD0)", "Medium (LOD1)", "Low (LOD2)" };
	constexpr std::array kTriangles = { 3738846u, 1880795u, 958097u };
	constexpr std::array kRayTracingMs = { kRayTracingReferenceMs, 74.733f, 70.532f };
	const auto tooltip = [&](size_t index)
	{
		if (ImGui::BeginItemTooltip())
		{
			ImGui::Text("BVH triangles  %+.1f%% vs High",
				100.0f * (static_cast<float>(kTriangles[index]) / kTriangles.front() - 1.0f));
			drawRayTracingBenchmark(kRayTracingMs[index], "High (Full)");
			ImGui::TextDisabled("Changing LOD rebuilds the shared BVH and resets history.");
			ImGui::TextDisabled("Missing mesh LODs use finer geometry.");
			ImGui::EndTooltip();
		}
	};
	const size_t lod = std::min(static_cast<size_t>(settings.ray_tracing_geometry_lod), kLabels.size() - 1);
	if (!ImGui::BeginCombo("Ray Tracing Geometry LOD", kLabels[lod]))
	{
		tooltip(lod);
		return false;
	}

	bool changed = false;
	for (size_t index = 0; index < kLabels.size(); ++index)
	{
		const bool selected = index == lod;
		if (ImGui::Selectable(kLabels[index], selected) && !selected)
		{
			settings.ray_tracing_geometry_lod = static_cast<render::ERayTracingGeometryLod>(index);
			changed = true;
		}
		if (selected)
		{
			ImGui::SetItemDefaultFocus();
		}
		tooltip(index);
	}
	ImGui::EndCombo();
	return changed;
}


static const char* getRayTraceResolutionLabel(render::ESoftwareGiPixelResolution resolution)
{
	using render::ESoftwareGiPixelResolution;
	switch (resolution)
	{
	case ESoftwareGiPixelResolution::kFull: return "Full";
	case ESoftwareGiPixelResolution::kHalf: return "Half";
	case ESoftwareGiPixelResolution::kQuarter: return "Quarter";
	case ESoftwareGiPixelResolution::kAdaptive: return "Adaptive 2x2";
	case ESoftwareGiPixelResolution::kAdaptive4x4: return "Adaptive 4x4";
	case ESoftwareGiPixelResolution::k1080p: return "Fixed 1080p";
	default: return "Unknown";
	}
}


static bool drawRayTraceQualityPreset(RenderPassSettings& settings)
{
	using Resolution = render::ESoftwareGiPixelResolution;
	struct Preset
	{
		const char* name;
		Resolution diffuse;
		Resolution specular;
		float sponza_ms;
		float village_ms;
	};
	// Combined indirect diffuse and reflections, median of 24 fixed-camera frames at 1080p.
	constexpr Preset kPresets[] = {
		{ "Full", Resolution::kFull, Resolution::kFull, 61.109f, 40.149f },
		{ "Quality", Resolution::kFull, Resolution::kAdaptive, 57.797f, 39.516f },
		{ "Balanced", Resolution::kAdaptive, Resolution::kAdaptive, 41.462f, 34.618f },
		{ "Performance", Resolution::kAdaptive4x4, Resolution::kAdaptive, 40.734f, 35.069f },
		{ "Half resolution", Resolution::kHalf, Resolution::kHalf, 0.0f, 0.0f },
	};
	const auto matches = [&](const Preset& preset)
	{
		return preset.diffuse == settings.software_gi_pixel_resolution && preset.specular == settings.software_specular_resolution;
	};
	const auto selected = std::find_if(std::begin(kPresets), std::end(kPresets), matches);
	const auto tooltip = [&](const Preset& preset)
	{
		if (ImGui::BeginItemTooltip())
		{
			ImGui::Text("Diffuse  %s", getRayTraceResolutionLabel(preset.diffuse));
			ImGui::Text("Specular %s", getRayTraceResolutionLabel(preset.specular));
			ImGui::TextDisabled("Shared by Software GI and Software Specular.");
			ImGui::Separator();
			if (preset.diffuse == Resolution::kHalf)
			{
				ImGui::TextUnformatted("75% fewer trace pixels per pass than Full. Output resolution stays unchanged.");
			}
			else
			{
				drawRelativeGpuTime("Sponza", preset.sponza_ms, kPresets[0].sponza_ms);
				drawRelativeGpuTime("Village Street", preset.village_ms, kPresets[0].village_ms);
				ImGui::TextDisabled("GI + reflections, 1080p, one ray, one bounce, hybrid SSR.");
				ImGui::TextDisabled("RTX 3070 Ti Laptop. Savings depend on the scene.");
			}
			ImGui::EndTooltip();
		}
	};
	bool changed = false;
	if (ImGui::BeginCombo("Trace Quality", selected != std::end(kPresets) ? selected->name : "Custom"))
	{
		for (const auto& preset : kPresets)
		{
			const bool is_selected = matches(preset);
			if (ImGui::Selectable(preset.name, is_selected) && !is_selected)
			{
				settings.software_gi_pixel_resolution = preset.diffuse;
				settings.software_specular_resolution = preset.specular;
				changed = true;
			}
			if (is_selected)
			{
				ImGui::SetItemDefaultFocus();
			}
			tooltip(preset);
		}
		ImGui::EndCombo();
	}
	else if (selected != std::end(kPresets))
	{
		tooltip(*selected);
	}
	else
	{
		ImGui::SetItemTooltip("Choose a shared preset or adjust individual trace resolutions in Advanced.");
	}
	ImGui::TextDisabled("Diffuse: %s  |  Specular: %s", getRayTraceResolutionLabel(settings.software_gi_pixel_resolution),
		getRayTraceResolutionLabel(settings.software_specular_resolution));
	return changed;
}


static bool drawRayTraceResolution(render::IRenderer& renderer, render::ESoftwareGiPixelResolution& value, bool allow_fixed)
{
	using render::ESoftwareGiPixelResolution;
	constexpr std::array kResolutions = { ESoftwareGiPixelResolution::kFull, ESoftwareGiPixelResolution::kHalf,
		ESoftwareGiPixelResolution::kQuarter, ESoftwareGiPixelResolution::kAdaptive, ESoftwareGiPixelResolution::kAdaptive4x4,
		ESoftwareGiPixelResolution::k1080p };
	constexpr std::array kDiffuseMs = { 42.359f, 12.117f, 4.166f, 0.0f, 0.0f, 42.359f };
	constexpr std::array kDiffuseTotalMs = { kRayTracingReferenceMs, 44.569f, 36.711f, 0.0f, 0.0f, kRayTracingReferenceMs };
	constexpr std::array kSpecularMs = { 32.474f, 9.182f, 3.001f };
	constexpr std::array kSpecularTotalMs = { kRayTracingReferenceMs, 51.874f, 44.729f };
	const size_t count = allow_fixed ? kResolutions.size() : kResolutions.size() - 1;
	const auto end = kResolutions.begin() + count;
	const auto selected = std::find(kResolutions.begin(), end, value);
	const size_t resolution = selected == end ? 0 : static_cast<size_t>(selected - kResolutions.begin());
	const render::RenderSettings& render_settings = renderer.getRenderSettings();
	char labels[kResolutions.size()][32];
	uint32_t pixels[kResolutions.size()]{};
	for (size_t index = 0; index < count; ++index)
	{
		const auto [width, height] = render::getSoftwareGiPixelTraceSize(render_settings.render_width, render_settings.render_height,
			kResolutions[index]);
		std::snprintf(labels[index], sizeof(labels[index]), "%u x %u (%s)", width, height, getRayTraceResolutionLabel(kResolutions[index]));
		pixels[index] = width * height;
	}

	const auto tooltip = [&](size_t index)
	{
		if (ImGui::BeginItemTooltip())
		{
			const uint32_t block_size = render::getAdaptiveRayBlockSize(kResolutions[index]);
			if (block_size > 1)
			{
				ImGui::Text("Coherent %u x %u blocks trace one receiver.", block_size, block_size);
				ImGui::TextUnformatted(block_size == 4 ? "Blocks split into 2 x 2 and individual receivers at discontinuities." :
					"Surface edges retain full resolution.");
				if (!allow_fixed)
				{
					ImGui::TextUnformatted("Sharp reflections and SSR contributions retain individual samples.");
				}
				ImGui::TextDisabled("Up to %.2f%% fewer primary rays in coherent blocks. Actual cost depends on the scene.",
					100.0f * (1.0f - 1.0f / static_cast<float>(block_size * block_size)));
				ImGui::TextDisabled("Changing the adaptive block size resets temporal history.");
				ImGui::EndTooltip();
				return;
			}
			const float difference = pixels[0] ? 100.0f * (static_cast<float>(pixels[index]) / pixels[0] - 1.0f) : 0.0f;
			ImGui::Text("Trace pixels  %+.1f%% vs Full", difference);
			if (allow_fixed)
			{
				drawRelativeGpuTime("Diffuse", kDiffuseMs[index], kDiffuseMs.front());
				drawRayTracingBenchmark(kDiffuseTotalMs[index], "Full (LOD0)");
			}
			else
			{
				drawRelativeGpuTime("Specular", kSpecularMs[index], kSpecularMs.front());
				drawRayTracingBenchmark(kSpecularTotalMs[index], "Full (LOD0)");
			}
			ImGui::TextDisabled(kResolutions[index] == ESoftwareGiPixelResolution::k1080p ?
				"Fixed stays at 1920 x 1080 when the viewport resizes." : "Relative to render size, capped at 1920 x 1080.");
			ImGui::TextDisabled("Changing trace size resets temporal history.");
			ImGui::EndTooltip();
		}
	};
	if (!ImGui::BeginCombo("Trace Resolution", labels[resolution]))
	{
		tooltip(resolution);
		return false;
	}

	bool changed = false;
	for (size_t index = 0; index < count; ++index)
	{
		const bool is_selected = index == resolution;
		if (ImGui::Selectable(labels[index], is_selected) && !is_selected)
		{
			value = kResolutions[index];
			changed = true;
		}
		if (is_selected)
		{
			ImGui::SetItemDefaultFocus();
		}
		tooltip(index);
	}
	ImGui::EndCombo();
	return changed;
}


static bool drawSharedRayTracingSettings(RenderPassSettings& settings, bool allow_pairing)
{
	ImGui::SeparatorText("Shared ray tracing");
	int bvh_mode = static_cast<int>(settings.ray_tracing_bvh_mode);
	bool changed = ImGui::Combo("Ray Tracing BVH", &bvh_mode,
		"Flat BVH\0Compressed BVH4\0Shared BLAS/TLAS\0Compressed Wide BLAS/TLAS\0");
	if (changed)
	{
		settings.ray_tracing_bvh_mode = static_cast<render::ERayTracingBvhMode>(bvh_mode);
	}
	ImGui::SetItemTooltip("Shared BLAS/TLAS partitions static triangles and keeps movable meshes instanced. "
		"Compressed BVH4 prioritizes tracing speed. Compressed Wide BLAS/TLAS minimizes hierarchy memory. "
		"Changing the mode rebuilds the BVH and resets denoiser history.");
	if (settings.ray_tracing_bvh_mode == render::ERayTracingBvhMode::kSpatialSharedBlas ||
		settings.ray_tracing_bvh_mode == render::ERayTracingBvhMode::kSpatialSharedWide)
	{
		changed |= drawSampleCount("Triangles per cluster (max)", settings.ray_tracing_cluster_triangles,
			render::kRayTracingClusterTriangleCounts);
		ImGui::SetItemTooltip("Maximum static triangles per spatial BLAS. Smaller clusters reduce bounds size but increase TLAS entries.");
		ImGui::TextDisabled(settings.ray_tracing_bvh_mode == render::ERayTracingBvhMode::kSpatialSharedWide ?
			"Shared compressed BVH4 nodes and triangle leaves." : "Shared BLAS buffer with alternate TLAS roots.");
	}
	if (settings.ray_tracing_bvh_mode == render::ERayTracingBvhMode::kCompressedWide4)
	{
		changed |= drawSampleCount("Triangles per leaf (max)", settings.ray_tracing_leaf_triangles, render::kRayTracingLeafTriangleCounts);
		ImGui::SetItemTooltip("Group small subtrees into triangle leaves. Larger leaves may reduce traversal at the cost of more triangle tests. "
			"Changing the limit rebuilds the BVH and resets denoiser history.");
		changed |= ImGui::Checkbox("Prune Deferred Nodes", &settings.ray_tracing_prune_pending);
		ImGui::SetItemTooltip("Store conservative entry distances for closest-hit traversal and skip pending nodes beyond the current hit. "
			"Uses the existing ray scratch buffer.");
	}
	int compaction = static_cast<int>(settings.ray_compaction);
	if (ImGui::Combo("Ray Compaction", &compaction, "Off\0Any Hit\0All rays\0Primary rays\0"))
	{
		settings.ray_compaction = static_cast<render::ERayCompactionMode>(compaction);
		changed = true;
	}
	ImGui::SetItemTooltip("Pack active rays before Radeon Rays traversal and scatter hits back to the original slots.");
	int sorting = static_cast<int>(settings.ray_sorting);
	if (ImGui::Combo("Primary Ray Sorting", &sorting, "Off\0Direction\0Origin + Direction\0"))
	{
		settings.ray_sorting = static_cast<render::ERaySortingMode>(sorting);
		changed = true;
	}
	ImGui::SetItemTooltip("Group active diffuse and specular primary rays into coherent buckets before traversal, then restore hit order.");
	changed |= ImGui::Checkbox("Reuse Shadow Visibility", &settings.reuse_shadow_visibility);
	ImGui::SetItemTooltip("Reuse any-hit results for identical world-space rays within a frame. Enables shadow ray compaction.");
	changed |= ImGui::Checkbox("Reuse Sun CSM", &settings.software_gi_sun_csm);
	ImGui::SetItemTooltip("Reuse confirmed CSM blockers at diffuse and specular hits. Trace clear, uncovered, or ambiguous samples.");
	if (allow_pairing)
	{
		changed |= ImGui::Checkbox("Pair GI and Specular Closest Hits", &settings.pair_gi_specular_primary_rays);
		ImGui::SetItemTooltip("Batch diffuse and specular closest hits in one Radeon Rays dispatch. Requires a larger traversal scratch buffer.");
		changed |= ImGui::Checkbox("Pair GI and Specular Bounces", &settings.pair_gi_specular_bounces);
		ImGui::SetItemTooltip("Trace the first diffuse continuation of both paths in one closest-hit dispatch. Also pairs primary rays.");
		changed |= ImGui::Checkbox("Pair GI and Specular Shadows", &settings.pair_gi_specular_shadows);
		ImGui::SetItemTooltip("Batch GI and specular shadow rays to each shared light in one any-hit dispatch. Also pairs primary rays.");
	}
	return changed;
}


static bool drawPassSettings(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer,
	RenderPassSettings& settings, bool advanced)
{
	bool changed = false;
	if (pass.enabled == &RenderPassSettings::gpu_mesh_culling)
	{
		changed |= ImGui::Checkbox("Hi-Z occlusion culling", &settings.gpu_occlusion_culling);
		ImGui::SetItemTooltip("Re-tests opaque bounds against the current depth prepass before G-buffer submission.");
		const std::optional<render::GpuMeshCullingStats> stats = settings.gpu_mesh_culling
			? renderer.getGpuMeshCullingStats() : std::nullopt;
		if (stats)
		{
			ImGui::Text("Total instances  %u", stats->total_instances);
			ImGui::Text("Visible instances  %u", stats->visible_instances);
			ImGui::Text("Occluded instances  %u", stats->occluded_instances);
		}
		else
		{
			ImGui::TextDisabled(settings.gpu_mesh_culling ? "No completed culling sample" : "Culling disabled");
		}
	}
	else if (pass.enabled == &RenderPassSettings::tiled_point_lights)
	{
		const std::optional<render::PointLightCullingStats> stats = settings.tiled_point_lights
			? renderer.getPointLightCullingStats() : std::nullopt;
		if (stats)
		{
			ImGui::Text("Checked lights  %u", stats->checked_lights);
			ImGui::Text("Lights in any tile  %u", stats->lights_in_tiles);
		}
		else
		{
			ImGui::TextDisabled(settings.tiled_point_lights ? "No completed culling sample" : "Culling disabled");
		}
	}
	else if (pass.enabled == &RenderPassSettings::directional_shadows)
	{
		scene::DirectionalLight& light = scene.getDirectionalLight();
		ImGui::DragFloat("Coverage width", &light.shadow_width, 0.1f, 0.1f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::DragFloat("Cascade distance", &light.cascade_shadow_distance, 1.0f, 0.0f, 1000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Zero uses a single shadow map.");
		int shadow_filter = static_cast<int>(light.shadow_filter);
		if (ImGui::Combo("Shadow filter", &shadow_filter, "PCF\0PCSS\0Unfiltered\0"))
		{
			light.shadow_filter = static_cast<scene::EShadowFilter>(shadow_filter);
		}
		ImGui::SetItemTooltip("Unfiltered uses one point-sampled depth comparison.");
		if (light.shadow_filter == scene::EShadowFilter::kPcss)
		{
			ImGui::DragFloat("Light angular radius (deg)", &light.shadow_light_angular_radius_degrees,
				0.05f, 0.0f, scene::kMaxShadowLightAngularRadiusDegrees, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Larger angles widen the penumbra. Zero uses PCF.");
		}
		ImGui::DragFloat("Depth bias", &light.shadow_depth_bias, 0.0001f, 0.0f, 1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::DragFloat("Normal bias", &light.shadow_normal_bias, 0.0001f, 0.0f, 1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
		float center[] = { light.shadow_center.x, light.shadow_center.y, light.shadow_center.z };
		if (ImGui::DragFloat3("Coverage center", center, 0.1f))
		{
			light.shadow_center = { center[0], center[1], center[2] };
		}
	}
	else if (pass.enabled == &RenderPassSettings::point_shadows)
	{
		constexpr uint32_t kMinimumBudget = 0;
		uint32_t budget = scene.getPointShadowMapBudget();
		if (ImGui::SliderScalar("Cubemap budget", ImGuiDataType_U32, &budget, &kMinimumBudget, &scene::kMaxPointShadowMaps, "%u",
			ImGuiSliderFlags_AlwaysClamp))
		{
			scene.setPointShadowMapBudget(budget);
		}
		ImGui::SetItemTooltip("Maximum number of point lights that render six shadow faces each frame.");
		using scene::EShadowFilter;
		const EShadowFilter filtered_mode = settings.point_shadow_pcss ? EShadowFilter::kPcss : EShadowFilter::kPcf;
		int shadow_filter = static_cast<int>(settings.point_shadow_filtering ? filtered_mode : EShadowFilter::kUnfiltered);
		if (ImGui::Combo("Shadow filter", &shadow_filter, "PCF\0PCSS\0Unfiltered\0"))
		{
			const EShadowFilter selected_filter = static_cast<EShadowFilter>(shadow_filter);
			settings.point_shadow_filtering = selected_filter != EShadowFilter::kUnfiltered;
			if (settings.point_shadow_filtering)
			{
				settings.point_shadow_pcss = selected_filter == EShadowFilter::kPcss;
			}
			changed = true;
		}
		ImGui::SetItemTooltip("PCSS uses Source Radius in the Point lights window. Unfiltered uses one point-sampled depth comparison.");
		constexpr uint32_t kMinimumStrength = 0;
		changed |= ImGui::SliderScalar("Shadow Strength", ImGuiDataType_U32, &settings.point_shadow_strength_percent,
			&kMinimumStrength, &render::kMaxPointShadowStrengthPercent, "%u%%", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Lower values let more direct point light reach shadowed surfaces.");
	}
	else if (pass.enabled == &RenderPassSettings::deferred_lighting)
	{
		changed |= ImGui::Checkbox("Specular anti-aliasing", &settings.specular_anti_aliasing);
		changed |= ImGui::Checkbox("Diffuse Sky HDR", &settings.diffuse_ibl_sky_visibility);
		if (settings.diffuse_ibl_sky_visibility)
		{
			using SkyVisibility = render::EDiffuseSkyVisibilityMethod;
			const bool brixelizer = settings.diffuse_ibl_sky_method == SkyVisibility::kBrixelizer;
			if (ImGui::BeginCombo("Diffuse Sky method", brixelizer ? "Brixelizer" : "Radeon Rays"))
			{
				if (ImGui::Selectable("Radeon Rays", !brixelizer))
				{
					settings.diffuse_ibl_sky_method = SkyVisibility::kRadeonRays;
					changed = true;
				}
				const bool available = render::isBrixelizerSkyVisibilityAvailable();
				if (ImGui::Selectable("Brixelizer", brixelizer, available ? 0 : ImGuiSelectableFlags_Disabled))
				{
					settings.diffuse_ibl_sky_method = SkyVisibility::kBrixelizer;
					changed = true;
				}
				if (!available && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				{
					ImGui::SetTooltip("Build Debug or Release with BorealUseBrixelizer enabled to stage the runtime.");
				}
				ImGui::EndCombo();
			}
			constexpr uint32_t kBrixelizerRayCounts[] = { 1, 2, 4, render::kMaxBrixelizerSkyRayCount };
			const bool use_brixelizer = settings.diffuse_ibl_sky_method == SkyVisibility::kBrixelizer;
			if (use_brixelizer)
			{
				if (settings.diffuse_ibl_sky_rays_per_pixel > render::kMaxBrixelizerSkyRayCount)
				{
					settings.diffuse_ibl_sky_rays_per_pixel = render::kMaxBrixelizerSkyRayCount;
					changed = true;
				}
				changed |= drawSampleCount("Sky rays per pixel", settings.diffuse_ibl_sky_rays_per_pixel, kBrixelizerRayCounts);
				float distance = std::min(settings.diffuse_ibl_sky_trace_distance, render::kMaxBrixelizerSkyDistance);
				if (ImGui::DragFloat("Sky trace distance", &distance, 1.0f, 1.0f,
					render::kMaxBrixelizerSkyDistance, "%.0f m", ImGuiSliderFlags_AlwaysClamp))
				{
					settings.diffuse_ibl_sky_trace_distance = distance;
					changed = true;
				}
			}
			else
			{
				ImGui::TextDisabled("Uses Software GI trace resolution and rays per pixel.");
				changed |= drawRayTracingGeometryLod(settings);
				changed |= ImGui::Checkbox("NRD RELAX sky irradiance", &settings.diffuse_ibl_sky_nrd_relax);
				ImGui::SetItemTooltip("Filter the directional HDR sky lighting used by Diffuse IBL.");
			}
			if (ImGui::Button("Preview Diffuse Sky HDR"))
			{
				renderer.setPassResourcePreview(Resource::kDiffuseSkyIrradiance);
			}
			ImGui::SetItemTooltip("Shows the visible sky contribution before scene intensity and material response.");
		}
		if (renderer.getPassResourcePreview() == Resource::kDiffuseSkyIrradiance)
		{
			if (ImGui::Button("Return to Final"))
			{
				renderer.setDebugView(DebugView::kFinal);
			}
		}
	}
	else if (pass.enabled == &RenderPassSettings::screen_space_global_illumination)
	{
		constexpr uint32_t kRayCounts[] = { render::kMinSsgiRayCount, 8, 16, render::kMaxSsgiRayCount };
		changed |= drawSampleCount("Ray count", settings.ssgi_ray_count, kRayCounts);
		changed |= drawSsgiTraceMethod(settings);
		changed |= ImGui::DragFloat("Max Trace Distance", &settings.ssgi_max_trace_distance, 0.1f,
			render::kMinSsgiTraceDistance, render::getSsgiMaxTraceDistance(settings.ssgi_trace_method), "%.1f m", ImGuiSliderFlags_AlwaysClamp);
		if (advanced)
		{
			ImGui::SeparatorText("Sampling and history");
			changed |= ImGui::Checkbox("Temporal accumulation", &settings.ssgi_temporal);
			changed |= drawScreenSpaceNoisePattern(settings.ssgi_noise_pattern);
		}
	}
	else if (pass.enabled == &RenderPassSettings::point_light_rsm)
	{
		ImGui::SeparatorText("Capture");
		constexpr uint32_t kMinRsmLights = 1;
		changed |= ImGui::SliderScalar("Max RSM lights", ImGuiDataType_U32, &settings.point_rsm_light_count, &kMinRsmLights,
			&render::kMaxPointRsmLights, "%u", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Uses the nearest shadow-casting point lights, within the point shadow cubemap budget.");
		ImGui::SeparatorText("Gather");
		if (advanced)
		{
			changed |= ImGui::Checkbox("Full-resolution reference", &settings.point_rsm_full_resolution);
			ImGui::SetItemTooltip("Evaluates the entire sample pool of each captured light at full resolution.");
			changed |= ImGui::Checkbox("Bounce visibility", &settings.point_rsm_visibility);
			ImGui::SetItemTooltip("Checks whether opaque imported meshes block bounced light.");
		}
		else if (settings.point_rsm_full_resolution)
		{
			ImGui::TextDisabled("Full-resolution reference active");
		}
		if (settings.point_rsm_full_resolution && renderer.getRenderSettings().debug_view == render::EDebugRenderView::kRsmHistoryLength)
		{
			renderer.setDebugView(render::EDebugRenderView::kRsmIndirect);
		}
		ImGui::BeginDisabled(settings.point_rsm_full_resolution);
		using render::EPointRsmResolution;
		constexpr std::array kResolutions = { EPointRsmResolution::k1080p, EPointRsmResolution::kFull, EPointRsmResolution::kHalf,
			EPointRsmResolution::kQuarter };
		constexpr std::array kResolutionLabels = { "Fixed", "Full", "Half", "Quarter" };
		const auto selected = std::find(kResolutions.begin(), kResolutions.end(), settings.point_rsm_resolution);
		int resolution = selected == kResolutions.end() ? 0 : static_cast<int>(selected - kResolutions.begin());
		const render::RenderSettings& render_settings = renderer.getRenderSettings();
		char labels[kResolutions.size()][24];
		const char* items[kResolutions.size()];
		for (size_t index = 0; index < kResolutions.size(); ++index)
		{
			const auto [width, height] = render::getPointRsmGatherSize(render_settings.render_width, render_settings.render_height,
				kResolutions[index]);
			std::snprintf(labels[index], sizeof(labels[index]), "%u x %u (%s)", width, height, kResolutionLabels[index]);
			items[index] = labels[index];
		}
		if (ImGui::Combo("Gather resolution", &resolution, items, static_cast<int>(kResolutions.size())))
		{
			settings.point_rsm_resolution = kResolutions[resolution];
			changed = true;
		}
		ImGui::SetItemTooltip("Fixed keeps the Gather buffer at 1920 x 1080 when the viewport resizes.");
		constexpr uint32_t kSamplesPerLight[] = { render::kMinPointRsmSamplesPerLight, 16, render::kMaxPointRsmSamplesPerLight };
		changed |= drawSampleCount("Samples per light", settings.point_rsm_samples_per_light, kSamplesPerLight);
		ImGui::SetItemTooltip("Gather samples per pixel for each captured light.");
		ImGui::SeparatorText("Denoising");
		int denoiser = settings.point_rsm_use_reblur ? 1 : 0;
		if (ImGui::Combo("Denoiser", &denoiser, "Built-in\0NVIDIA NRD (REBLUR)\0"))
		{
			settings.point_rsm_use_reblur = denoiser == 1;
			if (settings.point_rsm_use_reblur && renderer.getRenderSettings().debug_view == render::EDebugRenderView::kRsmHistoryLength)
			{
				renderer.setDebugView(render::EDebugRenderView::kRsmIndirect);
			}
			changed = true;
		}
		ImGui::SetItemTooltip("REBLUR accumulates its own history and gathers fresh samples at every pixel.");
		if (advanced && !settings.point_rsm_use_reblur)
		{
			changed |= ImGui::Checkbox("Temporal accumulation", &settings.point_rsm_temporal);
			ImGui::BeginDisabled(!settings.point_rsm_temporal);
			int update_pattern = static_cast<int>(settings.point_rsm_update_pattern);
			if (ImGui::Combo("Update pattern", &update_pattern, "Every pixel\0Checkerboard\0Tiles 64x16\0"))
			{
				settings.point_rsm_update_pattern = static_cast<render::EPointRsmUpdatePattern>(update_pattern);
				changed = true;
			}
			ImGui::SetItemTooltip("Checkerboard and tiles reuse compatible history on alternating pixels or 64 x 16 blocks of the gather buffer.");
			ImGui::EndDisabled();
		}
		ImGui::EndDisabled();
	}
	else if (pass.enabled == &RenderPassSettings::sky)
	{
		bool show_sun_disk = scene.showsSunDisk();
		if (ImGui::Checkbox("Show sun disk", &show_sun_disk))
		{
			scene.setShowSunDisk(show_sun_disk);
		}
		ImGui::SetItemTooltip("Show the sun in the sky at the directional light angle.");
	}
	else if (pass.enabled == &RenderPassSettings::screen_space_reflections)
	{
		int method = static_cast<int>(settings.ssr_trace_method);
		if (ImGui::Combo("Screen trace method", &method, "Linear\0AMD FidelityFX SSSR\0"))
		{
			settings.ssr_trace_method = static_cast<render::ESsgiTraceMethod>(method);
			changed = true;
		}
		ImGui::BeginDisabled(settings.ssr_trace_method == render::ESsgiTraceMethod::kFidelityFxSssr);
		changed |= drawScreenSpaceNoisePattern(settings.ssr_noise_pattern);
		constexpr uint32_t kStepCounts[] = { render::kAutoSsrStepCount, render::kMinSsrStepCount, 32, 64, 128, render::kMaxSsrStepCount };
		changed |= drawSampleCount("Trace steps", settings.ssr_step_count, kStepCounts);
		ImGui::SetItemTooltip("Auto uses a 5 cm step. Fixed counts distribute probes over the trace distance.");
		ImGui::EndDisabled();
		changed |= ImGui::DragFloat("Max Trace Distance", &settings.ssr_max_trace_distance, 0.05f,
			render::kMinSsrTraceDistance, render::kMaxSsrTraceDistance, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
	}
	else if (pass.enabled == &RenderPassSettings::software_specular_reflections)
	{
		int reflection_mode = settings.screen_space_reflections ? 1 : 0;
		if (ImGui::Combo("Reflection mode", &reflection_mode, "Software Specular\0SSR + Software Specular\0"))
		{
			settings.screen_space_reflections = reflection_mode == 1;
			settings.software_specular_ssr_fallback = true;
			changed = true;
		}
		ImGui::SetItemTooltip("Hybrid mode reuses SSR hits with at least 95%% confidence and traces the remaining reflections.");
		changed |= drawRayTracingGeometryLod(settings);
		if (advanced)
		{
			changed |= drawRayTraceResolution(renderer, settings.software_specular_resolution, false);
			changed |= drawSharedRayTracingSettings(settings, settings.software_gi_trace_pixels);
		}
		else
		{
			changed |= drawRayTraceQualityPreset(settings);
		}
	}
	else if (pass.enabled == &RenderPassSettings::taa)
	{
		using render::ETaaImplementation;
		int implementation = renderer.getRenderSettings().taa_implementation == ETaaImplementation::kCompute ? 1 : 0;
		if (ImGui::Combo("Implementation", &implementation, "Raster\0Compute\0"))
		{
			renderer.setTaaImplementation(implementation == 1 ? ETaaImplementation::kCompute : ETaaImplementation::kRaster);
		}
		changed |= ImGui::Checkbox("Projection jitter", &settings.taa_jitter);
		using render::ETaaDebugView;
		int debug_view = static_cast<int>(settings.taa_debug_view);
		if (ImGui::Combo("History debug view", &debug_view, "Off\0History weight\0History decision\0"))
		{
			settings.taa_debug_view = static_cast<ETaaDebugView>(debug_view);
			changed = true;
		}
		if (settings.taa_debug_view == ETaaDebugView::kHistoryDecision)
		{
			ImGui::TextUnformatted("Green: accepted | Yellow: color clamped");
			ImGui::TextUnformatted("Gray: no history | Blue: off-screen | Red: depth mismatch");
		}
	}
	else if (pass.enabled == &RenderPassSettings::exposure)
	{
		changed |= ImGui::Checkbox("Auto exposure", &settings.auto_exposure);
		const char* exposure_label = settings.auto_exposure ? "Compensation (EV)" : "Exposure (EV)";
		changed |= ImGui::SliderFloat(exposure_label, &settings.exposure_ev, scene::kMinExposureEv, scene::kMaxExposureEv,
			"%.1f", ImGuiSliderFlags_AlwaysClamp);
		if (settings.auto_exposure)
		{
			changed |= ImGui::DragFloat("Brighten (entering shade)", &settings.exposure_brighten_rate, 0.05f,
				render::kMinExposureAdaptationRate, render::kMaxExposureAdaptationRate, "%.2f 1/s", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Rate at which exposure increases when entering a darker area.");
			changed |= ImGui::DragFloat("Darken (entering sun)", &settings.exposure_darken_rate, 0.05f,
				render::kMinExposureAdaptationRate, render::kMaxExposureAdaptationRate, "%.2f 1/s", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Rate at which exposure decreases when entering a brighter area.");
		}
	}
	else
	{
		ImGui::TextDisabled("No adjustable parameters.");
	}
	return changed;
}


static void drawMethodFrameStatus(render::ERenderPassStatus state, const char* active, bool matches_configured)
{
	using State = render::ERenderPassStatus;
	ImGui::TextDisabled("Last frame");
	ImGui::SameLine();
	const ImVec4 status_color = state == State::kDisabled || state == State::kPending ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) :
		(wasPassScheduled(state) && matches_configured ? kNormalMetricColor : kElevatedMetricColor);
	ImGui::TextColored(status_color, "%s", active);
}


static void drawGiFrameStatus(const render::RenderPassFrameStatus& frame, GiMethod configured, bool enabled)
{
	using State = render::ERenderPassStatus;
	const State state = frame.get(Pass::kGlobalIllumination);
	const char* active = frame.gi_method == GiMethod::kNone ? getPassStatusLabel(state) : getGiMethodLabel(frame.gi_method);
	drawMethodFrameStatus(state, active, frame.gi_method == configured);

	const PassMask missing = enabled ? getGiMethodPasses(configured) & ~getGiMethodPasses(frame.gi_method) : 0;
	for (Pass pass : { Pass::kSsgi, Pass::kPointRsm, Pass::kSoftwareGi })
	{
		const State pass_state = frame.get(pass);
		if ((missing & passMask(pass)) != 0 && pass_state != state && pass_state != State::kDisabled && pass_state != State::kPending &&
			!wasPassScheduled(pass_state))
		{
			ImGui::TextDisabled("%s  %s", findPassMapPass(pass)->name, getPassStatusLabel(pass_state));
		}
	}
}


static bool drawSoftwareGiSettings(render::IRenderer& renderer, RenderPassSettings& settings, bool advanced)
{
	bool changed = drawRayTracingGeometryLod(settings);
	if (!settings.software_gi_trace_pixels)
	{
		changed |= drawSampleCount("Rays per probe", settings.software_gi_rays_per_probe, render::kSoftwareGiRayBudgets);
		if (advanced)
		{
			changed |= drawSharedRayTracingSettings(settings, false);
		}
		return changed;
	}

	changed |= advanced ? drawRayTraceResolution(renderer, settings.software_gi_pixel_resolution, true) : drawRayTraceQualityPreset(settings);
	changed |= ImGui::SliderScalar("Rays per Pixel", ImGuiDataType_U32, &settings.software_gi_rays_per_pixel,
		&render::kSoftwareGiMinRaysPerPixel, &render::kSoftwareGiMaxRaysPerPixel, "%u", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SetItemTooltip("Diffuse rays per trace pixel per frame, shared by Software GI and Radeon Rays HDR sky.");
	changed |= ImGui::SliderScalar("Diffuse Bounces", ImGuiDataType_U32, &settings.software_gi_diffuse_bounces,
		&render::kSoftwareGiMinDiffuseBounces, &render::kSoftwareGiMaxDiffuseBounces, "%u", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SetItemTooltip("Maximum diffuse surface hits. The merged path also samples the environment after the last hit.");
	if (settings.software_gi_ssgi_fallback)
	{
		changed |= drawSsgiTraceMethod(settings);
		changed |= ImGui::DragFloat("Screen trace distance", &settings.ssgi_max_trace_distance, 0.1f,
			render::kMinSsgiTraceDistance, render::getSsgiMaxTraceDistance(settings.ssgi_trace_method), "%.1f m", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Screen-space range before falling back to Radeon Rays for the same ray.");
		changed |= ImGui::Checkbox("Reuse confirmed screen hits", &settings.software_gi_reproject_hits);
		ImGui::SetItemTooltip("Projects BVH hits onto the G-buffer to reuse visible surface lighting and skip secondary rays.");
		if (settings.software_gi_diffuse_bounces != 1 || !settings.software_gi_sky_bounce)
		{
			ImGui::TextDisabled("Screen reuse requires one diffuse bounce and Sky Bounce.");
		}
	}
	int denoiser = static_cast<int>(settings.software_gi_pixel_denoiser);
	if (ImGui::Combo("Denoiser", &denoiser, "Temporal + Bilateral\0NVIDIA NRD (REBLUR)\0NVIDIA NRD (RELAX)\0"))
	{
		settings.software_gi_pixel_denoiser = static_cast<render::ESoftwareGiDenoiser>(denoiser);
		changed = true;
	}
	ImGui::SetItemTooltip("NRD requires the optional SDK runtime. The built-in filter is used if NRD is unavailable.");
	if (advanced)
	{
		changed |= drawSharedRayTracingSettings(settings, true);
		ImGui::SeparatorText("Diffuse sky");
		changed |= ImGui::Checkbox("Sky Bounce", &settings.software_gi_sky_bounce);
		ImGui::SetItemTooltip("Include reflected HDR environment lighting at diffuse hits.");
		changed |= ImGui::Checkbox("Merge Sky with Diffuse Bounces", &settings.software_gi_merge_sky_bounces);
		ImGui::SetItemTooltip("Use the next closest-hit ray to sample either the sky or another surface. Changes reset diffuse GI history.");
		changed |= ImGui::Checkbox("Sky Bounce Cache", &settings.software_gi_sky_bounce_cache);
		ImGui::SetItemTooltip("Reuse same-frame sky irradiance at terminal or separate diffuse bounces. Sharp reflections retain individual rays.");
		changed |= ImGui::Checkbox("Shared hit lighting cache", &settings.software_gi_hit_lighting_cache);
		ImGui::SetItemTooltip("Reuse diffuse radiance for sufficiently wide reflection footprints (one diffuse bounce). Sharp reflections trace normally.");
	}
	return changed;
}


static bool drawGlobalIlluminationSettings(scene::Scene& scene, render::IRenderer& renderer, RenderPassSettings& settings, bool advanced)
{
	const GiMethod mode = getConfiguredGiMethod(settings);
	switch (mode)
	{
	case GiMethod::kSsgi: return drawPassSettings(*findPassMapPass(Pass::kSsgi), scene, renderer, settings, advanced);
	case GiMethod::kRsm: return drawPassSettings(*findPassMapPass(Pass::kPointRsm), scene, renderer, settings, advanced);
	case GiMethod::kSoftwareProbes:
	case GiMethod::kSoftwarePixels:
	case GiMethod::kSsgiWithSoftwareGi: return drawSoftwareGiSettings(renderer, settings, advanced);
	case GiMethod::kNone:
		ImGui::TextDisabled("Select a GI mode to show its settings.");
		return false;
	case GiMethod::kSsgiWithRsm: break;
	}

	bool changed = false;
	if (ImGui::BeginTabBar("Hybrid GI settings"))
	{
		for (Pass pass : { Pass::kSsgi, Pass::kPointRsm })
		{
			const PassControls& controls = *findPassMapPass(pass);
			if (ImGui::BeginTabItem(pass == Pass::kSsgi ? "SSGI" : "RSM"))
			{
				ImGui::PushID(controls.name);
				changed |= drawPassSettings(controls, scene, renderer, settings, advanced);
				ImGui::PopID();
				ImGui::EndTabItem();
			}
		}
		ImGui::EndTabBar();
	}
	return changed;
}


static void drawGiPreview(render::IRenderer& renderer, const RenderPassSettings& settings)
{
	struct Preview
	{
		DebugView view;
		const char* label;
		PassMask passes = 0;
	};
	static constexpr Preview kPreviews[] = {
		{ DebugView::kFinal, "Final" },
		{ DebugView::kIndirectOnly, "Indirect Only" },
		{ DebugView::kSsgiRaw, "SSGI Raw", passMask(Pass::kSsgi) },
		{ DebugView::kRsmGather, "RSM Gather", passMask(Pass::kPointRsm) },
		{ DebugView::kRsmIndirect, "RSM Indirect", passMask(Pass::kPointRsm) },
		{ DebugView::kRsmHistoryLength, "RSM History Length", passMask(Pass::kPointRsm) },
		{ DebugView::kSoftwareGiProbes, "Software GI Probes", passMask(Pass::kSoftwareGi) },
		{ DebugView::kSoftwareGiSkyBounce, "Sky Bounce Only", passMask(Pass::kSoftwareGi) },
	};
	const DebugView current = renderer.getRenderSettings().debug_view;
	const auto selected = std::ranges::find(kPreviews, current, &Preview::view);
	const bool resource_preview = renderer.getPassResourcePreview() != Resource::kNone;
	const char* label = resource_preview ? "Pass Map resource" : (selected != std::end(kPreviews) ? selected->label : "Other debug view");
	if (!ImGui::BeginCombo("Debug View", label))
	{
		return;
	}

	const GiMethod method = getConfiguredGiMethod(settings);
	const PassMask passes = getGiMethodPasses(method);
	for (const Preview& option : kPreviews)
	{
		if ((option.passes != 0 && (option.passes & passes) == 0) ||
			(option.view == DebugView::kRsmHistoryLength && (settings.point_rsm_full_resolution || settings.point_rsm_use_reblur)) ||
			(option.view == DebugView::kSoftwareGiProbes && method != GiMethod::kSoftwareProbes) ||
			(option.view == DebugView::kSoftwareGiSkyBounce && !isSoftwarePixelGi(method)))
		{
			continue;
		}
		const bool active = option.view == current && !resource_preview;
		if (ImGui::Selectable(option.label, active))
		{
			renderer.setDebugView(option.view);
		}
		if (active)
		{
			ImGui::SetItemDefaultFocus();
		}
	}
	ImGui::EndCombo();
}


static bool drawAmbientOcclusionSettings(AoMethod method, RenderPassSettings& settings)
{
	bool changed = false;
	if (method == AoMethod::kXeGtao)
	{
		int quality = static_cast<int>(settings.xegtao_quality);
		if (ImGui::Combo("Quality", &quality, "Low\0Medium\0High\0Ultra\0"))
		{
			settings.xegtao_quality = static_cast<uint32_t>(quality);
			changed = true;
		}
		changed |= ImGui::SliderFloat("Radius (m)", &settings.xegtao_radius, 0.05f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		int denoise = static_cast<int>(settings.xegtao_denoise);
		if (ImGui::Combo("Denoise", &denoise, "Off\0Sharp\0Medium\0Soft\0NVIDIA NRD (RELAX)\0"))
		{
			settings.xegtao_denoise = static_cast<render::EXeGtaoDenoise>(denoise);
			changed = true;
		}
		ImGui::SetItemTooltip("NRD RELAX filters across frames and uses Soft if unavailable.");
		if (ImGui::CollapsingHeader("Advanced"))
		{
			auto& tuning = settings.xegtao_tuning;
			constexpr auto kClamp = ImGuiSliderFlags_AlwaysClamp;
			changed |= ImGui::SliderFloat("Final Power", &tuning.final_power, 0.5f, 5.0f, "%.2f", kClamp);
			ImGui::SetItemTooltip("Higher power darkens partially occluded areas.");
			changed |= ImGui::SliderFloat("Falloff Range", &tuning.falloff_range, 0.01f, 1.0f, "%.3f", kClamp);
			ImGui::SetItemTooltip("Fraction of the effective radius over which distant samples lose weight.");
			changed |= ImGui::SliderFloat("Thin Occluder Compensation", &tuning.thin_occluder_compensation, 0.0f, 0.7f, "%.2f", kClamp);
			ImGui::SetItemTooltip("Reduces the contribution of samples with a large view-depth separation.");
			changed |= ImGui::SliderFloat("Radius Multiplier", &tuning.radius_multiplier, 0.3f, 3.0f, "%.3f", kClamp);
			ImGui::SetItemTooltip("Scales the effective sampling radius used by the horizon and depth prefilter passes.");
			changed |= ImGui::SliderFloat("Sample Distribution Power", &tuning.sample_distribution_power, 1.0f, 3.0f, "%.2f", kClamp);
			ImGui::SetItemTooltip("Higher values place more samples near the receiving pixel.");
			changed |= ImGui::SliderFloat("Depth Mip Sampling Offset", &tuning.depth_mip_sampling_offset, 2.0f, 6.0f, "%.2f", kClamp);
			ImGui::SetItemTooltip("Higher values favor finer depth mip levels for distant samples.");
			if (ImGui::Button("Reset Advanced"))
			{
				tuning = {};
				changed = true;
			}
		}
		return changed;
	}

	constexpr uint32_t kSampleCounts[] = { render::kMinSsaoSampleCount, 16, 24, render::kMaxSsaoSampleCount };
	changed |= drawScreenSpaceNoisePattern(settings.ssao_noise_pattern);
	changed |= drawSampleCount("Sample count", settings.ssao_sample_count, kSampleCounts);
	changed |= ImGui::SliderFloat("Radius (m)", &settings.ssao_radius, 0.05f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	changed |= ImGui::SliderFloat("Power", &settings.ssao_power, 0.5f, 5.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	changed |= ImGui::Checkbox("Blur", &settings.ambient_occlusion_blur);
	return changed;
}


static void drawDebugViewPicker(render::IRenderer& renderer, std::span<const render::DebugRenderViewEntry> views)
{
	const DebugView current = renderer.getRenderSettings().debug_view;
	const bool resource_preview = renderer.getPassResourcePreview() != Resource::kNone;
	const auto active = std::ranges::find(views, current, &render::DebugRenderViewEntry::mode);
	const char* preview = resource_preview ? "Pass Map resource" : (active != views.end() ? active->label : "Other debug view");
	if (ImGui::BeginCombo("Debug View", preview))
	{
		for (const auto& view : views)
		{
			const bool selected = view.mode == current && !resource_preview;
			if (ImGui::Selectable(view.label, selected))
			{
				renderer.setDebugView(view.mode);
			}
			if (selected)
			{
				ImGui::SetItemDefaultFocus();
			}
		}
		ImGui::EndCombo();
	}
}


static void drawAoPreview(render::IRenderer& renderer)
{
	static constexpr render::DebugRenderViewEntry kViews[] = {
		{ "Final", DebugView::kFinal },
		{ "Ambient Occlusion", DebugView::kAmbientOcclusion },
		{ "Diffuse IBL Only", DebugView::kDiffuseIblOnly },
	};
	drawDebugViewPicker(renderer, kViews);
}


static void drawReflectionPreview(render::IRenderer& renderer)
{
	static constexpr render::DebugRenderViewEntry kViews[] = {
		{ "Final", DebugView::kFinal },
		{ "Reflection Sources", DebugView::kReflectionSources },
		{ "Indirect Specular Contribution", DebugView::kSoftwareSpecularContribution },
	};
	drawDebugViewPicker(renderer, kViews);
	if (renderer.getRenderSettings().debug_view == DebugView::kReflectionSources)
	{
		ImGui::TextColored(ImVec4(1.0f, 0.38f, 0.38f, 1.0f), "SSR");
		ImGui::SameLine();
		ImGui::TextColored(ImVec4(0.40f, 1.0f, 0.55f, 1.0f), "Indirect Specular");
		ImGui::SameLine();
		ImGui::TextColored(ImVec4(0.40f, 0.67f, 1.0f, 1.0f), "Specular IBL");
	}
}


#ifdef BOREAL_PROFILING

static std::span<const char* const> getPassProfilePaths(const PassControls& pass, const render::IRenderer& renderer)
{
	static constexpr const char* kMeshCulling[] = { "/Deferred renderer/GPU mesh culling", "/Deferred renderer/GPU occlusion depth hierarchy",
		"/Deferred renderer/GPU occlusion culling" };
	static constexpr const char* kDeferredLighting[] = {
		"/Deferred renderer/Indirect Diffuse/Primary Rays",
		"/Deferred renderer/DeferredLighting",
		"/Deferred renderer/Diffuse IBL sky Brixelizer",
		"/Deferred renderer/Brixelizer sky SDF update",
	};
	static constexpr const char* kSoftwareProbes[] = {
		"/Deferred renderer/Software GI closest hits", "/Deferred renderer/Software GI shadow rays",
		"/Deferred renderer/Software GI shadow hits", "/Deferred renderer/Software GI probe lighting", "/Deferred renderer/Software GI resolve",
	};
	static constexpr const char* kTranslucency[] = { "/Deferred renderer/Forward translucency" };
	const auto& frame = renderer.getPassFrameStatus();
	switch (pass.pass)
	{
	case Pass::kGpuMeshCulling: return kMeshCulling;
	case Pass::kDeferredLighting:
		return std::span<const char* const>(kDeferredLighting).subspan(isSoftwarePixelGi(frame.gi_method) ? 1 : 0);
	case Pass::kSoftwareGi:
		if (frame.gi_method == GiMethod::kSoftwareProbes)
		{
			return kSoftwareProbes;
		}
		break;
	case Pass::kForwardTranslucency: return kTranslucency;
	default: break;
	}
	return getPassTimingPaths(pass, renderer.getRenderSettings(), frame);
}


static std::string_view getPassProfileStagePath(std::string_view recorded_path, std::span<const char* const> paths)
{
	const size_t renderer_start = recorded_path.find("Deferred renderer/");
	if (renderer_start == std::string_view::npos || (renderer_start != 0 && recorded_path[renderer_start - 1] != '/'))
	{
		return {};
	}
	recorded_path.remove_prefix(renderer_start);
	for (std::string_view path : paths)
	{
		const size_t name_offset = path.find_last_of('/');
		path.remove_prefix(1);
		if (recorded_path == path || (recorded_path.starts_with(path) && recorded_path[path.size()] == '/'))
		{
			return recorded_path.substr(name_offset);
		}
	}
	return {};
}


static void drawPassProfileTimings(std::span<const char* const> paths, const core::Profiler::Timings& gpu_timings)
{
	struct Stage
	{
		std::string_view path;
		const core::Profiler::Timing* timing;
	};
	std::vector<Stage> stages;
	uint64_t frame = 0;
	for (const auto& [recorded_path, timing] : gpu_timings)
	{
		if (timing.gpu_frame == 0 || timing.gpu_frame < frame)
		{
			continue;
		}
		const std::string_view stage_path = getPassProfileStagePath(recorded_path, paths);
		if (stage_path.empty())
		{
			continue;
		}
		if (timing.gpu_frame > frame)
		{
			frame = timing.gpu_frame;
			stages.clear();
		}
		stages.push_back({ stage_path, &timing });
	}
	if (stages.empty())
	{
		ImGui::TextDisabled("Waiting for a completed GPU sample.");
		return;
	}

	std::ranges::stable_sort(stages, {}, [](const Stage& stage) { return stage.timing->order; });
	const auto now = core::TimingStatistics::Clock::now();
	bool has_recent_samples = false;
	TimingNode root;
	for (const Stage& stage : stages)
	{
		addTimingNode(root, stage.path, stage.timing->statistics);
		has_recent_samples |= stage.timing->statistics.isActive(now);
	}
	ImGui::TextDisabled("GPU frame %llu%s", static_cast<unsigned long long>(frame), has_recent_samples ? "" : "  |  Waiting for a new sample");
	ImGui::SetItemTooltip("Last is the latest invocation in this GPU frame.\n"
		"Avg is smoothed across samples. Peak is the highest sample in the current history.");
	drawTimingTable(root, "GPU stage", true);
}


static void drawPassProfile(const PassControls& pass, const render::IRenderer& renderer, const core::Profiler::Snapshot& timings,
	bool detailed_timings_enabled)
{
	if (!detailed_timings_enabled)
	{
		ImGui::TextDisabled("Detailed timing collection is off.");
		return;
	}

	const auto& frame = renderer.getPassFrameStatus();
	const auto status = frame.get(pass.pass);
	if (!wasPassScheduled(status))
	{
		ImGui::TextDisabled("%s", getPassStatusLabel(status));
		return;
	}
	if (pass.pass == Pass::kSsao && frame.ao_method != renderer.getRenderSettings().ambient_occlusion)
	{
		ImGui::TextDisabled("Waiting for the selected Ambient Occlusion method.");
		return;
	}
	if (pass.pass == Pass::kGlobalIllumination)
	{
		const PassMask executed = getGiMethodPasses(frame.gi_method);
		std::vector<const char*> paths;
		for (Pass method : { Pass::kSsgi, Pass::kPointRsm, Pass::kSoftwareGi })
		{
			if ((executed & passMask(method)) != 0)
			{
				const auto method_paths = getPassProfilePaths(*findPassMapPass(method), renderer);
				paths.insert(paths.end(), method_paths.begin(), method_paths.end());
			}
		}
		drawPassProfileTimings(paths, timings.gpu);
		return;
	}
	const auto paths = getPassProfilePaths(pass, renderer);
	if (paths.empty())
	{
		ImGui::TextDisabled("No separate GPU timing.");
		return;
	}
	drawPassProfileTimings(paths, timings.gpu);
}

#endif


static void drawBvhStats(render::IRenderer& renderer)
{
	const auto stats = renderer.getBvhStats();
	if (!stats)
	{
		ImGui::TextDisabled("Waiting for the shared Radeon Rays BVH.");
		return;
	}
	constexpr std::array names = { "Flat BVH", "Compressed BVH4", "Shared BLAS/TLAS", "Compressed Wide BLAS/TLAS" };
	const auto mode = static_cast<size_t>(stats->mode);
	ImGui::Text("%s | LOD%u", names[mode], stats->geometry_lod);
	ImGui::TextDisabled("Revision %llu", static_cast<unsigned long long>(stats->revision));
	ImGui::SeparatorText("Geometry");
	ImGui::Text("Triangles  %u", stats->triangles);
	if (stats->instance_count != 0)
	{
		ImGui::Text("BLAS  %u   Instances  %u", stats->blas_count, stats->instance_count);
		ImGui::Text("TLAS nodes  %llu", static_cast<unsigned long long>(stats->tlas_nodes));
	}
	ImGui::Text("Binary nodes  %llu", static_cast<unsigned long long>(stats->binary_nodes));
	ImGui::Text("Internal  %llu   Leaves  %llu", static_cast<unsigned long long>(stats->binary_nodes - stats->binary_leaves),
		static_cast<unsigned long long>(stats->binary_leaves));
	if (stats->wide_memory.buffer_bytes != 0)
	{
		if (stats->wide_nodes && stats->wide_leaves && stats->wide_records)
		{
			ImGui::Text("Wide nodes  %u", *stats->wide_nodes + *stats->wide_leaves);
			ImGui::Text("Internal  %u   Leaves  %u", *stats->wide_nodes, *stats->wide_leaves);
			if (stats->wide_record_capacity != 0)
			{
				ImGui::Text("Wide records  %u / %llu (%.1f%%)", *stats->wide_records,
					static_cast<unsigned long long>(stats->wide_record_capacity),
					100.0 * *stats->wide_records / stats->wide_record_capacity);
			}
			else
			{
				ImGui::Text("Wide records  %u / 0", *stats->wide_records);
			}
			ImGui::SetItemTooltip("Used GPU records versus reserved capacity. Uncompressed nodes store one record per child.");
		}
		else
		{
			ImGui::TextDisabled("Wide node count awaiting GPU readback.");
		}
	}
	if (stats->alternate_roots != 0)
	{
		ImGui::Text("Alternate entry roots  %u", stats->alternate_roots);
		ImGui::Text("Alternate TLAS internal nodes  %u", stats->alternate_tlas_nodes);
	}
	ImGui::SeparatorText("GPU memory");
	const auto total = stats->getTotalMemory();
	ImGui::Text("Total allocated  %.2f MiB", total.allocated_bytes / kBytesPerMiB);
	ImGui::TextDisabled("%.2f MiB buffer capacity | %.1f B per scene triangle",
		total.buffer_bytes / kBytesPerMiB, static_cast<double>(total.allocated_bytes) / stats->triangles);
	if (ImGui::BeginTable("BVH memory", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
	{
		ImGui::TableSetupColumn("Buffer");
		ImGui::TableSetupColumn("Capacity (MiB)");
		ImGui::TableSetupColumn("Allocated (MiB)");
		ImGui::TableHeadersRow();
		const auto row = [](const char* label, const render::BvhMemoryStats& memory)
		{
			if (memory.buffer_bytes == 0)
			{
				return;
			}
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(label);
			ImGui::TableNextColumn();
			ImGui::Text("%.2f", memory.buffer_bytes / kBytesPerMiB);
			ImGui::TableNextColumn();
			ImGui::Text("%.2f", memory.allocated_bytes / kBytesPerMiB);
		};
		row("Binary BVH", stats->binary_memory);
		row("Wide BVH", stats->wide_memory);
		row("Alternate TLAS", stats->alternate_tlas_memory);
		row("Instance / primitive remap", stats->remap_memory);
		ImGui::EndTable();
	}
	ImGui::Text("Build scratch (temporary)  %.2f MiB", stats->build_scratch.allocated_bytes / kBytesPerMiB);
	ImGui::TextWrapped("Active hierarchy GPU allocations, including retained binary fallback. "
		"Build scratch, retired hierarchies, ray buffers and surface shading data are excluded from the total.");
	ImGui::SeparatorText("Traversal");
	static bool sample_traversal = false;
	ImGui::Checkbox("Sample traversal", &sample_traversal);
	ImGui::SetItemTooltip("Sample one in 64 ray slots in engine-owned scene traversal. Disable when measuring GPU time.");
	if (sample_traversal)
	{
		renderer.setRayTraceStatsEnabled(true, true);
		if (const auto rays = renderer.getRayTraceStats())
		{
			const auto row = [](const char* label, const render::BvhTraversalCounts& counts)
			{
				if (counts.sampled_rays != 0)
				{
					ImGui::Text("%s  %.2f nodes/ray  %.2f triangles/ray", label,
						static_cast<double>(counts.node_visits) / counts.sampled_rays,
						static_cast<double>(counts.triangle_tests) / counts.sampled_rays);
					ImGui::TextDisabled("%u sampled rays, %u node visits (~%.2f M/frame)", counts.sampled_rays,
						counts.node_visits, 64.0 * counts.node_visits / 1000000.0);
				}
			};
			row("Closest", rays->closest);
			row("Any", rays->any);
			if (rays->closest.sampled_rays == 0 && rays->any.sampled_rays == 0)
			{
				ImGui::TextDisabled("No engine-owned scene traversal samples.");
			}
		}
	}
}


static void drawGiRayStats(render::IRenderer& renderer)
{
	renderer.setRayTraceStatsEnabled(true);
	const auto stats = renderer.getRayTraceStats();
	if (!stats)
	{
		ImGui::TextDisabled("Waiting for Radeon Rays traces.");
		return;
	}

	static constexpr std::array labels{
		"Diffuse / Primary (shared)", "Diffuse / Primary (GI)", "Diffuse / Bounce", "Diffuse / Sky bounce",
		"Diffuse / Sun shadow", "Diffuse / Point shadow", "Specular / Primary", "Specular / Bounce", "Specular / Sun shadow",
		"Specular / Point shadow", "Probes / Primary", "Probes / Sun", "Probes / Point light"
	};
	static_assert(labels.size() == static_cast<size_t>(render::ERayTraceStage::kCount));

	ImGui::TextDisabled("Radeon Rays | Frame %llu", static_cast<unsigned long long>(stats->frame));
	if (!ImGui::BeginTable("Radeon Rays counters", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
	{
		return;
	}
	ImGui::TableSetupColumn("Stage", ImGuiTableColumnFlags_WidthStretch);
	ImGui::TableSetupColumn("Sent", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("000000000").x);
	ImGui::TableSetupColumn("Valid", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("000000000").x);
	ImGui::TableSetupColumn("Traced", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("000000000").x);
	ImGui::TableSetupColumn("Clear", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("000000000").x);
	ImGui::TableSetupColumn("Valid %", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("100.0%").x);
	ImGui::TableHeadersRow();
	for (size_t index = 0; index < labels.size(); ++index)
	{
		const auto& stage = stats->stages[index];
		if (stage.submitted == 0)
		{
			continue;
		}
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(labels[index]);
		ImGui::TableNextColumn();
		ImGui::Text("%u", stage.submitted);
		ImGui::TableNextColumn();
		ImGui::Text("%u", stage.valid);
		ImGui::TableNextColumn();
		ImGui::Text("%u", stage.traced);
		ImGui::TableNextColumn();
		ImGui::Text("%u", stage.valid - stage.hits);
		ImGui::TableNextColumn();
		ImGui::Text("%.1f%%", 100.0f * stage.valid / stage.submitted);
	}
	ImGui::EndTable();
	for (const auto sun : { render::ERayTraceStage::kGiSun, render::ERayTraceStage::kSpecularSun })
	{
		const auto index = static_cast<size_t>(sun);
		const auto& stage = stats->stages[index];
		const uint32_t total = stage.valid + stage.csm_resolved;
		if (stage.submitted != 0 && renderer.getRenderSettings().passes.software_gi_sun_csm && total != 0)
		{
			ImGui::Text("%s: CSM %u / %u (%.1f%%), fallback %u (%.1f%%)", labels[index], stage.csm_resolved, total,
				100.0f * stage.csm_resolved / total, stage.valid, 100.0f * stage.valid / total);
		}
	}
	ImGui::TextDisabled("Traced counts active rays after visibility reuse.");
	ImGui::TextWrapped("Clear counts valid rays that found no geometry within their trace distance.");
	ImGui::TextWrapped("Diffuse closest hits supply both the sky and geometry GI signals.");
}


static void drawPassWindow(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer, bool& is_open, bool& pinned,
	bool& advanced_settings
#ifdef BOREAL_PROFILING
	, const core::Profiler::Snapshot& timings, bool detailed_timings_enabled
#endif
)
{
	const bool gi_group = pass.pass == Pass::kGlobalIllumination;
	const bool specular_pass = pass.pass == Pass::kSoftwareSpecular;
	const bool ao_pass = pass.pass == Pass::kSsao;
	const bool has_mode = gi_group || ao_pass;
	ImGui::SetNextWindowSize(ImVec2(480.0f, has_mode ? 510.0f : 360.0f), ImGuiCond_FirstUseEver);
	if (beginPinnableWindow(pass.name, is_open, pinned))
	{
		if (!pass.enabled)
		{
			drawReflectionPreview(renderer);
#ifdef BOREAL_PROFILING
			drawPassProfile(pass, renderer, timings, detailed_timings_enabled);
#else
			ImGui::TextDisabled("GPU profiling is unavailable in this build.");
#endif
			ImGui::End();
			return;
		}
		RenderPassSettings settings = renderer.getRenderSettings().passes;
		bool changed = drawPassEnabled("Enabled", pass, settings);
		if (has_mode)
		{
			const auto& frame = renderer.getPassFrameStatus();
			if (gi_group)
			{
				changed |= drawGiMethodPicker("Mode", renderer, settings);
				drawGiFrameStatus(frame, getConfiguredGiMethod(settings), settings.global_illumination);
				drawGiPreview(renderer, settings);
			}
			else
			{
				drawAoMethodPicker("Mode", renderer);
				const auto state = frame.get(Pass::kSsao);
				const char* active = wasPassScheduled(state) ? getAoMethodLabel(frame.ao_method) : getPassStatusLabel(state);
				drawMethodFrameStatus(state, active, frame.ao_method == renderer.getRenderSettings().ambient_occlusion);
				if (wasPassScheduled(state) && frame.ao_method == AoMethod::kXeGtao &&
					settings.xegtao_denoise == render::EXeGtaoDenoise::kNrdRelax)
				{
					ImGui::TextDisabled("%s", frame.ao_nrd_active ? "NRD RELAX active" : "Soft fallback");
				}
				drawAoPreview(renderer);
			}
		}

		if (ImGui::BeginTabBar("Pass sections"))
		{
			if (ImGui::BeginTabItem("Settings"))
			{
				if (gi_group || specular_pass)
				{
					bool advanced = advanced_settings;
					if (drawProfileButton("Simple", !advanced))
					{
						advanced = false;
					}
					ImGui::SameLine();
					if (drawProfileButton("Advanced", advanced))
					{
						advanced = true;
					}
					if (advanced_settings != advanced)
					{
						advanced_settings = advanced;
						ImGui::MarkIniSettingsDirty();
					}
					ImGui::Spacing();
				}
				if (gi_group)
				{
					changed |= drawGlobalIlluminationSettings(scene, renderer, settings, advanced_settings);
				}
				else if (ao_pass)
				{
					changed |= drawAmbientOcclusionSettings(renderer.getRenderSettings().ambient_occlusion, settings);
				}
				else
				{
					changed |= drawPassSettings(pass, scene, renderer, settings, !specular_pass || advanced_settings);
				}
				ImGui::EndTabItem();
			}
#ifdef BOREAL_PROFILING
			if (ImGui::BeginTabItem("Profile"))
			{
				drawPassProfile(pass, renderer, timings, detailed_timings_enabled);
				ImGui::EndTabItem();
			}
#endif
			if ((gi_group || specular_pass) && ImGui::BeginTabItem("BVH"))
			{
				drawBvhStats(renderer);
				ImGui::EndTabItem();
			}
			if (gi_group && ImGui::BeginTabItem("Rays"))
			{
				drawGiRayStats(renderer);
				ImGui::EndTabItem();
			}
			ImGui::EndTabBar();
		}
		if (changed)
		{
			renderer.setPassSettings(settings);
		}
	}
	ImGui::End();
}


static void drawCounterValue(int64_t value)
{
	char label[24];
	std::snprintf(label, sizeof(label), "%lld", static_cast<long long>(value));
	const float space = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(label).x;
	if (space > 0.0f)
	{
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + space);
	}
	ImGui::TextUnformatted(label);
}


static void drawDebugCounters(const std::vector<core::DebugStatSample>& stats)
{
	const float value_width = ImGui::CalcTextSize("-9223372036854775808").x;
	const float sample_width = ImGui::CalcTextSize("Last frame").x;
	bool has_group = false;
	size_t group_start = 0;
	while (group_start < stats.size())
	{
		const std::string& group = stats[group_start].group;
		size_t group_end = group_start + 1;
		while (group_end < stats.size() && stats[group_end].group == group)
		{
			++group_end;
		}

		if (stats[group_start].type == core::EDebugStatType::kMemory)
		{
			group_start = group_end;
			continue;
		}
		has_group = true;
		if (ImGui::TreeNodeEx(group.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
		{
			if (ImGui::BeginTable("Counters", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
			{
				ImGui::TableSetupColumn("Counter", ImGuiTableColumnFlags_WidthStretch);
				ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, value_width);
				ImGui::TableSetupColumn("Sample", ImGuiTableColumnFlags_WidthFixed, sample_width);
				ImGui::TableHeadersRow();
				for (size_t index = group_start; index < group_end; ++index)
				{
					const core::DebugStatSample& stat = stats[index];
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(stat.name.c_str());
					ImGui::TableNextColumn();
					drawCounterValue(stat.value);
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(stat.type == core::EDebugStatType::kFrameCounter ? "Last frame" : "Current");
				}
				ImGui::EndTable();
			}
			ImGui::TreePop();
		}
		group_start = group_end;
	}
	if (!has_group)
	{
		ImGui::TextDisabled("No counters registered.");
	}
}


static void drawDescriptorStatistics(const render::DescriptorStatistics& statistics)
{
	if (ImGui::BeginTable("Descriptor heap statistics", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
	{
		const float count_width = (std::max)(ImGui::CalcTextSize("4294967295").x, ImGui::CalcTextSize("Peak used").x);
		ImGui::TableSetupColumn("Heap", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Capacity", ImGuiTableColumnFlags_WidthFixed, count_width);
		ImGui::TableSetupColumn("Used", ImGuiTableColumnFlags_WidthFixed, count_width);
		ImGui::TableSetupColumn("Free", ImGuiTableColumnFlags_WidthFixed, count_width);
		ImGui::TableSetupColumn("Peak used", ImGuiTableColumnFlags_WidthFixed, count_width);
		ImGui::TableHeadersRow();

		const auto draw_heap = [](const char* name, const render::DescriptorHeapStatistics& heap)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(name);
			ImGui::TableNextColumn();
			drawCounterValue(heap.capacity);
			ImGui::TableNextColumn();
			drawCounterValue(heap.used);
			ImGui::TableNextColumn();
			drawCounterValue(heap.capacity - heap.used);
			ImGui::TableNextColumn();
			drawCounterValue(heap.peak_used);
		};
		draw_heap("RTV", statistics.rtv);
		draw_heap("DSV", statistics.dsv);
		draw_heap("CBV/SRV/UAV (CPU)", statistics.cpu_cbv_srv_uav);
		draw_heap("CBV/SRV/UAV (shader-visible)", statistics.shader_visible_cbv_srv_uav);
		ImGui::EndTable();
	}
	ImGui::Text("Largest shader-visible free range: %u", statistics.largest_shader_visible_free_range);
}


static void drawPointLights(scene::Scene& scene, bool& is_open, bool& pinned, bool& show_positions, bool& show_radius, int& guide_light_number)
{
	ImGui::SetNextWindowSize(ImVec2(400.0f, 420.0f), ImGuiCond_FirstUseEver);
	if (beginPinnableWindow("Point lights", is_open, pinned))
	{
		std::vector<scene::PointLight>& lights = scene.getPointLights();
		ImGui::Checkbox("Show positions", &show_positions);
		ImGui::SetItemTooltip("Show light positions. Left-click a marker in the viewport to toggle its light.");
		ImGui::SameLine();
		ImGui::Checkbox("Show radius", &show_radius);
		ImGui::SetItemTooltip("Show the radius of the selected point light.");
		const int max_light_number = std::max(1, static_cast<int>(lights.size()));
		guide_light_number = std::clamp(guide_light_number, 1, max_light_number);
		if (show_radius && !lights.empty())
		{
			ImGui::SliderInt("Radius for point light", &guide_light_number, 1, max_light_number, "#%d", ImGuiSliderFlags_AlwaysClamp);
		}
		for (size_t index = 0; index < lights.size(); ++index)
		{
			ImGui::PushID(static_cast<int>(index));
			ImGui::SeparatorText(("Point light " + std::to_string(index + 1)).c_str());
			scene::PointLight& light = lights[index];
			ImGui::Checkbox("Enabled", &light.enabled);
			ImGui::Checkbox("Cast shadows", &light.casts_shadows);
			float position[] = { light.position.x, light.position.y, light.position.z };
			if (ImGui::DragFloat3("Position", position, 0.05f))
			{
				light.position = { position[0], position[1], position[2] };
			}
			float color[] = { light.color.x, light.color.y, light.color.z };
			if (ImGui::ColorEdit3("Color", color, ImGuiColorEditFlags_Float))
			{
				light.color = { color[0], color[1], color[2] };
			}
			ImGui::DragFloat("Intensity", &light.intensity, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::DragFloat("Radius", &light.radius, 0.05f, 0.01f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			if (light.casts_shadows)
			{
				ImGui::DragFloat("Source Radius (m)", &light.source_radius, 0.01f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
				ImGui::SetItemTooltip("Emitter radius for PCSS, limited by the light radius. Zero uses PCF.");
			}
			const bool remove = ImGui::Button("Remove");
			ImGui::PopID();
			if (remove)
			{
				lights.erase(lights.begin() + index);
				if (guide_light_number > static_cast<int>(index + 1))
				{
					--guide_light_number;
				}
				break;
			}
		}

		ImGui::BeginDisabled(lights.size() >= scene::kMaxPointLights);
		if (ImGui::Button("Add point light"))
		{
			lights.emplace_back();
		}
		ImGui::EndDisabled();
	}
	ImGui::End();
}


DebugMenu::DebugMenu(render::IRenderDevice& render_device, const std::vector<std::string>& scene_names,
	const std::string& active_scene_name)
	: render_device_(render_device)
	, scene_names_(scene_names)
	, active_scene_name_(active_scene_name)
	, pass_windows_(std::size(kPasses))
	, statistics_(std::make_unique<Statistics>(render_device.getAdapterIdentifier()))
{}


void DebugMenu::configureGui(const std::string& settings_file_name)
{
	ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
	ImFontConfig config;
	config.SizePixels = kDebugMenuFontSize;
	config.OversampleH = 1;
	config.OversampleV = 1;
	config.PixelSnapH = true;
	if (atlas.Fonts.empty())
	{
		atlas.AddFontDefault(&config);
	}

	config.SizePixels = kProfileStatsFontSize;
	profile_stats_font_ = atlas.AddFontDefault(&config);
	config.SizePixels = kPassMapTitleFontSize;
	pass_map_title_font_ = atlas.AddFontDefault(&config);
	render::ImGuiBackend::reserveFontScale(kPassMapMaximumZoom);
	configureLayout(settings_file_name);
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
		(pass_map_.isVisible(visible_) || (isShowingProfileStats() && timing_trees_visible_) || hasVisiblePassProfile());
#endif
}


bool DebugMenu::shouldCaptureCpuMap() const
{
	return detailed_timings_enabled_ && cpu_map_window_.isVisible(visible_) && !cpu_map_.isFrozen();
}
#endif


void DebugMenu::recordFrameInterval(float seconds, core::TimingStatistics::Clock::time_point now)
{
	statistics_->recordFrameInterval(seconds * 1000.0f, now);
}


void DebugMenu::discardPendingFrameTiming()
{
	statistics_->discardPendingFrameTiming();
}


void DebugMenu::recordFrameEvent(EFrameEvent type, std::string_view detail)
{
	statistics_->recordFrameEvent(type, detail);
}


void DebugMenu::recordCpuTimes(const CpuFrameTimes& times)
{
	statistics_->recordCpuTimes(times);
}


DebugMenu::SceneRequest DebugMenu::draw(scene::Scene& scene, render::IRenderer& renderer)
{
#ifdef BOREAL_PROFILING
	timing_trees_visible_ = false;
#endif
	SceneRequest scene_request;
	const float menu_height = visible_ ? drawMenuBar(scene, renderer, scene_request) : 0.0f;
	const render::RenderSettings& render_settings = renderer.getRenderSettings();
	if (directional_light_.isVisible(visible_))
	{
		if (beginPinnableWindow("Directional light", directional_light_.open, directional_light_.pinned))
		{
			scene::DirectionalLight& light = scene.getDirectionalLight();
			ImGui::Checkbox("Enabled", &light.enabled);
			float direction[] = { light.direction_to_light.x, light.direction_to_light.y, light.direction_to_light.z };
			if (ImGui::SliderFloat3("Direction to light", direction, -1.0f, 1.0f))
			{
				light.direction_to_light = { direction[0], direction[1], direction[2] };
			}

			float color[] = { light.color.x, light.color.y, light.color.z };
			if (ImGui::ColorEdit3("Color", color, ImGuiColorEditFlags_Float))
			{
				light.color = { color[0], color[1], color[2] };
			}
			ImGui::Checkbox("Use lux", &light.use_lux);
			ImGui::DragFloat(light.use_lux ? "Illuminance (lx)" : "Intensity", &light.intensity, light.use_lux ? 1.0f : 0.05f);
			if (light.intensity < 0.0f)
			{
				light.intensity = 0.0f;
			}
		}
		ImGui::End();
		directional_light_.pinned &= directional_light_.open;
	}
	if (point_lights_.isVisible(visible_))
	{
		drawPointLights(scene, point_lights_.open, point_lights_.pinned,
			show_point_light_positions_, show_point_light_radius_, point_light_guide_number_);
		point_lights_.pinned &= point_lights_.open;
	}
	const bool map_visible = pass_map_.isVisible(visible_);
#ifdef BOREAL_PROFILING
	const bool show_pass_timings = detailed_timings_enabled_ && (map_visible || hasVisiblePassProfile());
	core::Profiler::Snapshot timings = show_pass_timings ? core::Profiler::getSnapshot() : core::Profiler::Snapshot{};
	if (map_visible)
	{
		updatePassMapGpuTimings(pass_map_frame_.gpu_timings, timings, render_settings, renderer.getPassFrameStatus());
	}
#endif
	const PassControls* selected_pass = nullptr;
	if (map_visible)
	{
		selected_pass = drawPassMap(renderer, pass_map_.open, pass_map_.pinned, pass_map_frame_, pass_map_focus_, pass_map_navigation_,
			pass_map_title_font_);
		pass_map_.pinned &= pass_map_.open;
		if (selected_pass)
		{
			WindowState& window = pass_windows_[static_cast<size_t>(selected_pass - kPasses)];
			window.open = true;
			window.pinned |= !visible_;
			ImGui::MarkIniSettingsDirty();
		}
	}
#ifdef BOREAL_PROFILING
	if (cpu_map_window_.isVisible(visible_))
	{
		ImGui::SetNextWindowSize(ImVec2(980.0f, 480.0f), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowBgAlpha(0.98f);
		if (beginPinnableWindow("CPU Map", cpu_map_window_.open, cpu_map_window_.pinned))
		{
			cpu_map_.draw(detailed_timings_enabled_);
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
		if (&pass == selected_pass)
		{
			ImGui::SetNextWindowFocus();
		}
#ifdef BOREAL_PROFILING
		drawPassWindow(pass, scene, renderer, window.open, window.pinned, window.advanced_settings, timings, detailed_timings_enabled_);
#else
		drawPassWindow(pass, scene, renderer, window.open, window.pinned, window.advanced_settings);
#endif
		window.pinned &= window.open;
	}
	if (isShowingProfileStats())
	{
		const bool advanced = statistics_->isAdvanced();
		ImGui::SetNextWindowPos(ImVec2(12.0f, menu_height + 8.0f), ImGuiCond_FirstUseEver);
		ImGuiWindowFlags flags = statistics_->prepareWindow();
		if (!visible_)
		{
			flags |= ImGuiWindowFlags_NoTitleBar;
			ImGui::SetNextWindowBgAlpha(0.72f);
		}
		else if (advanced)
		{
			ImGui::SetNextWindowBgAlpha(0.98f);
		}
		ImGui::PushFont(render::ImGuiBackend::getFontForScale(profile_stats_font_));
		if (beginPinnableWindow("Profile Stats", profile_stats_.open, profile_stats_.pinned, flags))
		{
			statistics_->update(render_device_);
			if (!advanced)
			{
				statistics_->drawSimple(render_device_);
			}
			else
			{
				statistics_->drawAdvancedSummary(render_settings.render_width, render_settings.render_height);
				ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(0.15f, 0.17f, 0.18f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_TabHovered, ImVec4(0.26f, 0.37f, 0.36f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_TabSelected, ImVec4(0.19f, 0.27f, 0.26f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, kNormalMetricColor);
				if (ImGui::BeginTabBar("Profile views"))
				{
					if (ImGui::BeginTabItem("Frame Timing"))
					{
						if (ImGui::BeginChild("Timing details"))
						{
							statistics_->drawAdvancedTimings();
						}
						ImGui::EndChild();
						ImGui::EndTabItem();
					}
					if (ImGui::BeginTabItem("Memory"))
					{
						if (ImGui::BeginChild("Memory details"))
						{
							statistics_->drawAdvancedMemory(render_device_, active_scene_name_);
						}
						ImGui::EndChild();
						ImGui::EndTabItem();
					}
					if (ImGui::BeginTabItem("Counters"))
					{
						if (ImGui::BeginChild("Counter details"))
						{
							ImGui::SeparatorText("Descriptor heaps");
							if (drawProfileButton("Reset Peaks"))
							{
								render_device_.resetDescriptorPeaks();
							}
							ImGui::SetItemTooltip("Start tracking descriptor heap peaks from current usage.");
							drawDescriptorStatistics(render_device_.getDescriptorStatistics());
							ImGui::SeparatorText("Engine counters");
							drawDebugCounters(core::DebugStats::getSnapshot());
						}
						ImGui::EndChild();
						ImGui::EndTabItem();
					}
#ifdef BOREAL_PROFILING
					if (ImGui::BeginTabItem("Timing Trees"))
					{
						if (ImGui::BeginChild("Timing trees"))
						{
							timing_trees_visible_ = true;
							if (detailed_timings_enabled_)
							{
								if (!show_pass_timings)
								{
									timings = core::Profiler::getSnapshot();
								}
								if (ImGui::CollapsingHeader("CPU zones", ImGuiTreeNodeFlags_DefaultOpen))
								{
									ImGui::PushID("cpu_timings");
									drawTimingTree(timings.cpu);
									ImGui::PopID();
								}
								if (ImGui::CollapsingHeader("GPU zones (last completed)", ImGuiTreeNodeFlags_DefaultOpen))
								{
									ImGui::PushID("gpu_timings");
									drawTimingTree(timings.gpu);
									ImGui::PopID();
								}
							}
							else
							{
								ImGui::TextDisabled("Detailed timing collection is off.");
							}
						}
						ImGui::EndChild();
						ImGui::EndTabItem();
					}
#endif
					ImGui::EndTabBar();
				}
				ImGui::PopStyleColor(4);
			}
		}
		ImGui::End();
		ImGui::PopFont();
		profile_stats_.pinned &= profile_stats_.open;
	}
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
	return scene_request;
}


void DebugMenu::handleLightGuideClick(scene::Scene& scene)
{
	std::vector<scene::PointLight>& lights = scene.getPointLights();
	if (!show_point_light_positions_ || lights.empty() || ImGui::GetIO().WantCaptureMouse ||
		!ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseDown(ImGuiMouseButton_Right))
	{
		return;
	}

	const ImGuiViewport& viewport = *ImGui::GetMainViewport();
	const ImVec2 maximum(viewport.Pos.x + viewport.Size.x, viewport.Pos.y + viewport.Size.y);
	const size_t selected = std::min(static_cast<size_t>(point_light_guide_number_), lights.size()) - 1;
	const auto hit = render::pickPointLightGuide(scene, scene.getCamera().getViewProjectionMatrix(),
		viewport.Pos, maximum, 1.0f, selected, ImGui::GetMousePos());
	if (hit)
	{
		lights[*hit].enabled = !lights[*hit].enabled;
		point_light_guide_number_ = static_cast<int>(*hit + 1);
	}
}


void DebugMenu::drawLightGuides(const scene::Scene& scene) const
{
	if ((!show_point_light_positions_ && !show_point_light_radius_) || scene.getPointLights().empty())
	{
		return;
	}

	const ImGuiViewport& viewport = *ImGui::GetMainViewport();
	const ImVec2 maximum(viewport.Pos.x + viewport.Size.x, viewport.Pos.y + viewport.Size.y);
	const size_t selected = std::min(static_cast<size_t>(point_light_guide_number_), scene.getPointLights().size()) - 1;
	render::drawPointLightGuides(*ImGui::GetBackgroundDrawList(), scene, scene.getCamera().getViewProjectionMatrix(),
		viewport.Pos, maximum, 1.0f, selected, show_point_light_radius_, show_point_light_positions_);
}


DebugMenu::~DebugMenu() = default;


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
		if (std::string_view(name) == kProfileModeSettingsName)
		{
			return menu.statistics_.get();
		}
		if (std::string_view(name) == kPassMapSettingsName)
		{
			return &menu.pass_map_navigation_;
		}
		return menu.findWindowState(name);
	};
	handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler* settings, void* entry, const char* text)
	{
		DebugMenu& menu = *static_cast<DebugMenu*>(settings->UserData);
		const std::string_view line = text;
		if (entry == menu.statistics_.get())
		{
			if (line == "Advanced=0" || line == "Advanced=1")
			{
				menu.statistics_->setAdvanced(line.back() == '1');
			}
			return;
		}
		if (entry == &menu.pass_map_navigation_)
		{
			readPassMapSettings(menu.pass_map_navigation_, line);
			return;
		}
		WindowState& window = *static_cast<WindowState*>(entry);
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
	};
	handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* settings, ImGuiTextBuffer* output)
	{
		const DebugMenu& menu = *static_cast<DebugMenu*>(settings->UserData);
		const auto write_window = [output](const char* name, const WindowState& window)
		{
			output->appendf("[%s][%s]\nOpen=%d\nPinned=%d\n", kDebugLayoutSettingsType, name, window.open, window.open && window.pinned);
			if (window.advanced_settings)
			{
				output->appendf("AdvancedSettings=1\n");
			}
			output->append("\n");
		};
		write_window("Directional light", menu.directional_light_);
		write_window("Point lights", menu.point_lights_);
		write_window("Pass Map", menu.pass_map_);
		writePassMapSettings(menu.pass_map_navigation_, *output);
		write_window("Profile Stats", menu.profile_stats_);
#ifdef BOREAL_PROFILING
		write_window("CPU Map", menu.cpu_map_window_);
#endif
		write_window("ImGui Metrics", menu.imgui_metrics_);
		for (size_t index = 0; index < menu.pass_windows_.size(); ++index)
		{
			if (!isGiPass(kPasses[index].pass))
			{
				write_window(kPasses[index].name, menu.pass_windows_[index]);
			}
		}
		output->appendf("[%s][%s]\nAdvanced=%d\n\n", kDebugLayoutSettingsType, kProfileModeSettingsName, menu.statistics_->isAdvanced());
	};
	ImGui::AddSettingsHandler(&handler);
	ImGui::GetIO().IniFilename = layout_ini_path_.c_str();
	ImGui::LoadIniSettingsFromDisk(layout_ini_path_.c_str());
	const std::pair<const char*, const char*> renamed_windows[] = {
		{ "Global Illumination", "Indirect Diffuse" },
		{ "Software Specular Reflections", "Indirect Specular" },
	};
	for (const auto& [old_name, new_name] : renamed_windows)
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
		{ "Pass Map", &pass_map_ },
		{ "Profile Stats", &profile_stats_ },
#ifdef BOREAL_PROFILING
		{ "CPU Map", &cpu_map_window_ },
#endif
		{ "ImGui Metrics", &imgui_metrics_ },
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


float DebugMenu::drawMenuBar(scene::Scene& scene, render::IRenderer& renderer, SceneRequest& scene_request)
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
			scene_request.restart_level = ImGui::MenuItem("Restart Level", nullptr, false, !active_scene_name_.empty());
			if (!scene_names_.empty())
			{
				ImGui::Separator();
			}
			for (const std::string& scene_name : scene_names_)
			{
				const bool active = scene_name == active_scene_name_;
				if (ImGui::MenuItem(scene_name.c_str(), nullptr, active) && !active)
				{
					scene_request.scene_name = scene_name;
				}
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Render"))
		{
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

			pass_map_.drawMenuItem("Pass Map");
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
				const int current = settings.fxaa ? 1 : (settings.taa ? 2 : 0);
				const char* modes[] = { "Off", "FXAA", "TAA" };
				for (int mode = 0; mode < static_cast<int>(std::size(modes)); ++mode)
				{
					if (ImGui::MenuItem(modes[mode], nullptr, mode == current))
					{
						settings.fxaa = mode == 1;
						settings.taa = mode == 2;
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
		ImGui::EndMainMenuBar();
	}
	ImGui::PopStyleColor(3);
	ImGui::PopStyleVar();
	return menu_height;
}


}  // namespace engine
