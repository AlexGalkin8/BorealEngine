#include "debugmenu.h"

#include <engine/core/utility/debugstats.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/renderer.h>
#include <engine/scene/scene.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string_view>
#include <utility>

#pragma comment(lib, "pdh.lib")


namespace engine {

static constexpr double kBytesPerMiB = 1024.0 * 1024.0;
static constexpr double kBytesPerGiB = 1024.0 * kBytesPerMiB;
static constexpr float kTimingBarMinScaleMs = 5.0f;
static constexpr float kTimingScaleHeadroom = 1.25f;
static constexpr float kProfileStatsFontSize = 16.0f;
static constexpr ImVec4 kNormalMetricColor(0.53f, 0.84f, 0.74f, 1.0f);
static constexpr ImVec4 kElevatedMetricColor(0.99f, 0.75f, 0.38f, 1.0f);
static constexpr ImVec4 kCriticalMetricColor(0.97f, 0.49f, 0.42f, 1.0f);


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
	if (open && !ImGui::GetCurrentWindow()->Hidden)
	{
		drawWindowPin(pinned);
	}
	return draw_contents;
}


void DebugMenu::WindowState::drawMenuItem(const char* label)
{
	ImGui::MenuItem(label, nullptr, &open);
	pinned &= open;
}


class DebugMenu::Statistics
{
public:
	explicit Statistics(uint64_t adapter_id)
		: gpu_instance_prefix_(std::format(L"pid_{}_luid_0x{:08x}_0x{:08x}_",
			GetCurrentProcessId(), static_cast<uint32_t>(adapter_id >> 32), static_cast<uint32_t>(adapter_id)))
	{}

	void recordFrameTime(float milliseconds, core::TimingStatistics::Clock::time_point now)
	{
		const int64_t time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
		latest_frame_bucket_ = time_ms / kFrameHistoryBucketMs;
		const uint64_t frame_number = ++frame_history_sample_count_;
		FrameHistoryBucket& bucket = frame_history_[static_cast<size_t>(latest_frame_bucket_ % kFrameHistoryBucketCount)];
		if (bucket.index != latest_frame_bucket_ || milliseconds > bucket.worst_ms)
		{
			bucket = { latest_frame_bucket_, frame_number, milliseconds };
		}
	}

	void recordCpuTimes(const CpuFrameTimes& times)
	{
		const core::TimingStatistics::Clock::time_point now = core::TimingStatistics::Clock::now();
		cpu_frame_times_.add(times.before_present_ms, now);
		cpu_update_times_.add(times.update_ms, now);
		cpu_render_times_.add(times.render_ms, now);
		cpu_ui_times_.add(times.ui_ms, now);
		cpu_present_times_.add(times.present_ms, now);
		++frame_count_;
	}

	bool isAdvanced() const { return advanced_; }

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

	void drawSimple(render::IRenderDevice& render_device, float frame_ms)
	{
		const float start = ImGui::GetCursorPosX();
		const float width = ImGui::GetContentRegionAvail().x;
		const float label_width = ImGui::CalcTextSize("GPU  000.0 ms").x + ImGui::GetStyle().ItemSpacing.x;
		drawFrameSummary("Frame", frame_ms);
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

	void drawAdvancedSummary(const core::TimingStatistics& frame_times, uint32_t width, uint32_t height)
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
			const float latest_ms = frame_times.getLatest();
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
			const float average_ms = frame_times.getAverage();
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
		ImGui::Spacing();
	}

	void drawAdvancedTimings()
	{
		drawFrameHistory(4.0f);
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

	void drawAdvancedMemory(render::IRenderDevice& render_device) const
	{
		ImGui::SeparatorText("Process RAM");
		if (ImGui::BeginTable("Process memory", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
		{
			ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Size (MiB)");
			ImGui::TableHeadersRow();
			drawProcessMemory("Working set", working_set_, "Showcase memory currently resident in physical RAM.");
			drawProcessMemory("Private bytes", private_bytes_, "Committed memory reserved for Showcase alone, including nonresident memory.");
			ImGui::EndTable();
		}

		ImGui::SeparatorText("GPU memory / DXGI budgets");
		if (ImGui::BeginTable("GPU memory", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
		{
			ImGui::TableSetupColumn("Segment", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Used (MiB)");
			ImGui::TableSetupColumn("Budget (MiB)");
			ImGui::TableSetupColumn("Budget used");
			ImGui::TableHeadersRow();
			const render::VideoMemoryStatistics memory = render_device.getVideoMemoryStatistics();
			drawVideoMemory("Local", memory.local);
			drawVideoMemory("Non-local", memory.non_local);
			ImGui::EndTable();
		}
	}

	void drawModeButton()
	{
		if (drawProfileButton(advanced_ ? "Simple" : "Advanced"))
		{
			advanced_ = !advanced_;
			restore_advanced_size_ = advanced_;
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

	void drawCpuFrameTimes() const
	{
		ImGui::SeparatorText("CPU main thread");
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
	};

	using FrameHistory = std::array<FrameHistoryBucket, kFrameHistoryBucketCount>;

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

	void drawFrameHistory(float height_in_lines = 3.0f)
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

		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const float height = height_in_lines * ImGui::GetTextLineHeight();
		ImGui::Dummy(ImVec2(width, height));
		ImDrawList& draw_list = *ImGui::GetWindowDrawList();
		draw_list.AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), ImGui::GetColorU32(ImGuiCol_FrameBg));

		const float segment_width = width / kFrameHistoryBucketCount;
		const float scale = (std::max)(1.0f, worst_ms * kTimingScaleHeadroom);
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
			const ImVec2 point(origin.x + segment_width * (static_cast<float>(offset) + 0.5f),
				origin.y + (height - 1.0f) * (1.0f - time_ms / scale));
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
		draw_list.PopClipRect();

		if (ImGui::IsItemHovered())
		{
			const int offset = std::clamp(static_cast<int>((ImGui::GetMousePos().x - origin.x) / segment_width), 0, kFrameHistoryBucketCount - 1);
			const FrameHistoryBucket sample = getFrameBucket(history, first + offset);
			if (sample.frame_number != 0)
			{
				const float seconds_from_end = (kFrameHistoryBucketCount - 1 - offset) * (kFrameHistoryBucketMs / 1000.0f);
				ImGui::SetTooltip("Frame #%llu  /  %.2f ms\n%.2f s %s\nSlowest frame in this %d ms interval",
					static_cast<unsigned long long>(sample.frame_number), sample.worst_ms, seconds_from_end, frozen ? "before freeze" : "ago",
					kFrameHistoryBucketMs);
			}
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
		drawMemoryMeter("RAM", working_set_, process_memory_available_ ? physical_memory_ : 0, bar_left,
			"Showcase working set relative to total system RAM.");
		const render::VideoMemorySegment local = render_device.getVideoMemoryStatistics().local;
		drawMemoryMeter("GPU local", local.usage, local.available ? local.budget : 0, bar_left, "Local GPU memory usage relative to the DXGI budget.");
	}

	void drawProcessMemory(const char* label, uint64_t bytes, const char* description) const
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(label);
		ImGui::SetItemTooltip("%s", description);
		ImGui::TableNextColumn();
		if (process_memory_available_)
		{
			ImGui::Text("%.1f", bytes / kBytesPerMiB);
		}
		else
		{
			ImGui::TextDisabled("--");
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

	static void drawVideoMemory(const char* label, const render::VideoMemorySegment& segment)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(label);
		ImGui::TableNextColumn();
		if (segment.available)
		{
			ImGui::Text("%.1f", segment.usage / kBytesPerMiB);
			ImGui::TableNextColumn();
			ImGui::Text("%.1f", segment.budget / kBytesPerMiB);
			ImGui::TableNextColumn();
			if (segment.budget > 0)
			{
				const double usage = 100.0 * static_cast<double>(segment.usage) / static_cast<double>(segment.budget);
				ImGui::TextColored(getUsageColor(usage), "%.1f%%", usage);
				return;
			}
			ImGui::TextDisabled("--");
			return;
		}
		ImGui::TextDisabled("--");
		ImGui::TableNextColumn();
		ImGui::TextDisabled("--");
		ImGui::TableNextColumn();
		ImGui::TextDisabled("--");
	}

	void sample(render::IRenderDevice& render_device, uint64_t now_ms)
	{
		const HANDLE process = GetCurrentProcess();
		PROCESS_MEMORY_COUNTERS_EX memory = {};
		memory.cb = sizeof(memory);
		process_memory_available_ = K32GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)) != FALSE;
		working_set_ = memory.WorkingSetSize;
		private_bytes_ = memory.PrivateUsage;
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
	int64_t latest_frame_bucket_ = -1;
	int64_t frozen_frame_bucket_ = -1;
	uint64_t frame_history_sample_count_ = 0;
	uint64_t last_sample_ms_ = 0;
	uint64_t previous_cpu_ticks_ = 0;
	uint64_t frame_count_ = 0;
	uint64_t previous_frame_count_ = 0;
	size_t working_set_ = 0;
	size_t private_bytes_ = 0;
	uint64_t physical_memory_ = 0;
	double cpu_usage_ = -1.0;
	double gpu_usage_ = -1.0;
	double gpu_busy_estimate_ = -1.0;
	bool process_memory_available_ = false;
	ImVec2 advanced_size_ = ImVec2(710.0f, 490.0f);
	bool advanced_ = false;
	bool restore_advanced_size_ = false;
	bool simple_memory_open_ = false;
};

#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)

struct TimingNode
{
	std::string name;
	std::vector<TimingNode> children;
	const core::TimingStatistics* history = nullptr;
};


static void drawTimingNode(const TimingNode& node, core::TimingStatistics::Clock::time_point now)
{
	const core::TimingStatistics* history = node.history;
	const bool is_leaf = node.children.empty();
	const ImGuiTreeNodeFlags flags = is_leaf ? ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen : ImGuiTreeNodeFlags_None;
	const bool stale = history && !history->isActive(now);
	if (stale)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
	}
	const bool open = history
		? ImGui::TreeNodeEx(node.name.c_str(), flags, "%s  %.3f ms  (avg %.3f)", node.name.c_str(), history->getLatest(), history->getAverage())
		: ImGui::TreeNodeEx(node.name.c_str(), flags);
	if (stale)
	{
		ImGui::PopStyleColor();
	}
	if (!open || is_leaf)
	{
		return;
	}

	for (const TimingNode& child : node.children)
	{
		drawTimingNode(child, now);
	}
	ImGui::TreePop();
}


static void drawTimingTree(const core::Profiler::Timings& timings)
{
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
		TimingNode* node = &root;
		std::string_view path = timing->first;
		for (;;)
		{
			const size_t separator = path.find('/');
			const std::string_view name = path.substr(0, separator);
			const auto child = std::find_if(node->children.begin(), node->children.end(), [name](const TimingNode& entry)
			{
				return entry.name == name;
			});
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
				node->history = &timing->second.statistics;
				break;
			}
			path.remove_prefix(separator + 1);
		}
	}
	const core::TimingStatistics::Clock::time_point now = core::TimingStatistics::Clock::now();
	for (const TimingNode& child : root.children)
	{
		drawTimingNode(child, now);
	}
}

#endif


using render::RenderPassSettings;

struct PassControls
{
	const char* name;
	bool RenderPassSettings::* enabled;
#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
	const char* gpu_path = nullptr;
#endif
};

#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
#define PASS_TIMING_PATH(name) , "/Render frame/Deferred renderer/" name
#else
#define PASS_TIMING_PATH(name)
#endif

static constexpr PassControls kPasses[] = {
	{ "Depth prepass", &RenderPassSettings::depth_prepass PASS_TIMING_PATH("Depth prepass") },
	{ "G-buffer", &RenderPassSettings::gbuffer PASS_TIMING_PATH("G-buffer") },
	{ "Directional shadows", &RenderPassSettings::directional_shadows PASS_TIMING_PATH("DirectionalShadow") },
	{ "SSAO", &RenderPassSettings::ambient_occlusion PASS_TIMING_PATH("Raster SSAO") },
	{ "Deferred lighting", &RenderPassSettings::deferred_lighting PASS_TIMING_PATH("DeferredLighting") },
	{ "Sky", &RenderPassSettings::sky PASS_TIMING_PATH("Sky") },
	{ "Screen-space reflections", &RenderPassSettings::screen_space_reflections PASS_TIMING_PATH("Screen-space reflections") },
	{ "Fog", &RenderPassSettings::fog },
	{ "Forward translucency", &RenderPassSettings::forward_translucency },
	{ "Postprocess", &RenderPassSettings::postprocess PASS_TIMING_PATH("Postprocess") },
	{ "TAA", &RenderPassSettings::taa PASS_TIMING_PATH("Postprocess/Raster TAA") },
	{ "Exposure", &RenderPassSettings::exposure },
	{ "Motion blur", &RenderPassSettings::motion_blur },
	{ "Depth of field", &RenderPassSettings::depth_of_field },
	{ "Bloom", &RenderPassSettings::bloom },
	{ "Lens flare", &RenderPassSettings::lens_flare },
	{ "Tone mapping", &RenderPassSettings::tone_mapping },
	{ "FXAA", &RenderPassSettings::fxaa PASS_TIMING_PATH("Postprocess/FXAA") },
};

#undef PASS_TIMING_PATH


static bool drawPassSettings(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer, RenderPassSettings& settings)
{
	bool changed = false;
	if (pass.enabled == &RenderPassSettings::directional_shadows)
	{
		scene::DirectionalLight& light = scene.getDirectionalLight();
		ImGui::DragFloat("Coverage width", &light.shadow_width, 0.1f, 0.1f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::DragFloat("Cascade distance", &light.cascade_shadow_distance, 1.0f, 0.0f, 1000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Zero uses a single shadow map.");
		int shadow_filter = static_cast<int>(light.shadow_filter);
		if (ImGui::Combo("Shadow filter", &shadow_filter, "PCF\0PCSS\0"))
		{
			light.shadow_filter = static_cast<scene::EShadowFilter>(shadow_filter);
		}
		if (light.shadow_filter == scene::EShadowFilter::kPcss)
		{
			ImGui::DragFloat("Light angular radius (deg)", &light.shadow_light_angular_radius_degrees,
				0.05f, 0.0f, scene::kMaxShadowLightAngularRadiusDegrees, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		}
		ImGui::DragFloat("Depth bias", &light.shadow_depth_bias, 0.0001f, 0.0f, 1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::DragFloat("Normal bias", &light.shadow_normal_bias, 0.0001f, 0.0f, 1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
		float center[] = { light.shadow_center.x, light.shadow_center.y, light.shadow_center.z };
		if (ImGui::DragFloat3("Coverage center", center, 0.1f))
		{
			light.shadow_center = { center[0], center[1], center[2] };
		}
	}
	else if (pass.enabled == &RenderPassSettings::ambient_occlusion)
	{
		using render::EAmbientOcclusion;
		int implementation = renderer.getRenderSettings().ambient_occlusion == EAmbientOcclusion::kCompute ? 1 : 0;
		if (ImGui::Combo("Implementation", &implementation, "Raster\0Compute\0"))
		{
			renderer.setAmbientOcclusion(implementation == 1 ? EAmbientOcclusion::kCompute : EAmbientOcclusion::kRaster);
		}
		changed |= ImGui::Checkbox("Blur", &settings.ambient_occlusion_blur);
		changed |= ImGui::SliderFloat("Radius", &settings.ssao_radius, 0.05f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		changed |= ImGui::SliderFloat("Power", &settings.ssao_power, 0.5f, 5.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	}
	else if (pass.enabled == &RenderPassSettings::deferred_lighting)
	{
		changed |= ImGui::Checkbox("Specular anti-aliasing", &settings.specular_anti_aliasing);
	}
	else if (pass.enabled == &RenderPassSettings::screen_space_reflections)
	{
		changed |= ImGui::DragFloat("Max Trace Distance", &settings.ssr_max_trace_distance, 0.05f,
			render::kMinSsrTraceDistance, render::kMaxSsrTraceDistance, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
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


#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)

static void drawPassProfile(const char* path, const core::Profiler::Snapshot& timings)
{
	if (!path)
	{
		ImGui::TextDisabled("No separate GPU timing.");
		return;
	}

	const auto timing = std::find_if(timings.gpu.begin(), timings.gpu.end(), [path](const core::Profiler::Timings::value_type& entry)
	{
		const std::string_view recorded_path = entry.first;
		return recorded_path == std::string_view(path).substr(1) || recorded_path.ends_with(path);
	});
	if (timing == timings.gpu.end())
	{
		ImGui::TextDisabled("Waiting for a completed GPU sample.");
		return;
	}

	const core::TimingStatistics& history = timing->second.statistics;
	ImGui::Text("Current: %.3f ms", history.getLatest());
	ImGui::Text("Avg: %.3f ms", history.getAverage());
	ImGui::Text("Max: %.3f ms", history.getMaximum());
	if (!history.isActive(core::TimingStatistics::Clock::now()))
	{
		ImGui::TextDisabled("No recent GPU samples.");
	}
}

#endif


static void drawPassWindow(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer, bool& is_open, bool& pinned
#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
	, const core::Profiler::Snapshot& timings
#endif
)
{
	ImGui::SetNextWindowSize(ImVec2(400.0f, 340.0f), ImGuiCond_FirstUseEver);
	if (beginPinnableWindow(pass.name, is_open, pinned))
	{
		RenderPassSettings settings = renderer.getRenderSettings().passes;
		bool changed = ImGui::Checkbox("Enabled", &(settings.*pass.enabled));
		if (changed && pass.enabled == &RenderPassSettings::taa && settings.taa)
		{
			settings.fxaa = false;
		}
		if (changed && pass.enabled == &RenderPassSettings::fxaa && settings.fxaa)
		{
			settings.taa = false;
		}
		ImGui::SeparatorText("Settings");
		changed |= drawPassSettings(pass, scene, renderer, settings);
		if (changed)
		{
			renderer.setPassSettings(settings);
		}

#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
		ImGui::SeparatorText("Profile");
		const bool compute_ssao = pass.enabled == &RenderPassSettings::ambient_occlusion
			&& renderer.getRenderSettings().ambient_occlusion == render::EAmbientOcclusion::kCompute;
		const bool compute_taa = pass.enabled == &RenderPassSettings::taa
			&& renderer.getRenderSettings().taa_implementation == render::ETaaImplementation::kCompute;
		const char* gpu_path = compute_ssao ? "/Render frame/Deferred renderer/Compute SSAO" : pass.gpu_path;
		drawPassProfile(compute_taa ? "/Render frame/Deferred renderer/Postprocess/Compute TAA" : gpu_path, timings);
#elif defined(BOREAL_PROFILING)
		ImGui::SeparatorText("Profile");
		ImGui::TextDisabled("GPU profiling is available in Debug builds.");
#endif
	}
	ImGui::End();
}


static void drawDebugStats(const std::vector<core::DebugStatSample>& stats, bool memory)
{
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

		if ((stats[group_start].type == core::EDebugStatType::kMemory) != memory)
		{
			group_start = group_end;
			continue;
		}
		has_group = true;
		if (memory || ImGui::TreeNodeEx(group.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
		{
			const int column_count = memory ? 2 : 3;
			if (ImGui::BeginTable("Counters", column_count, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
			{
				ImGui::TableSetupColumn("Counter", ImGuiTableColumnFlags_WidthStretch);
				ImGui::TableSetupColumn(memory ? "Size (MiB)" : "Value");
				if (!memory)
				{
					ImGui::TableSetupColumn("Sample");
				}
				ImGui::TableHeadersRow();
				for (size_t index = group_start; index < group_end; ++index)
				{
					const core::DebugStatSample& stat = stats[index];
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(stat.name.c_str());
					ImGui::TableNextColumn();
					if (memory)
					{
						ImGui::Text("%.2f", stat.value / kBytesPerMiB);
					}
					else
					{
						ImGui::Text("%lld", static_cast<long long>(stat.value));
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(stat.type == core::EDebugStatType::kFrameCounter ? "Last frame" : "Current");
					}
				}
				ImGui::EndTable();
			}
			if (!memory)
			{
				ImGui::TreePop();
			}
		}
		group_start = group_end;
	}
	if (!has_group)
	{
		ImGui::TextDisabled("%s", memory ? "No tracked allocations." : "No counters registered.");
	}
}


static void drawDescriptorStatistics(const render::DescriptorStatistics& statistics)
{
	if (ImGui::BeginTable("Descriptor heap statistics", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
	{
		ImGui::TableSetupColumn("Heap", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Capacity");
		ImGui::TableSetupColumn("Used");
		ImGui::TableSetupColumn("Free");
		ImGui::TableSetupColumn("Peak used");
		ImGui::TableHeadersRow();

		const auto draw_heap = [](const char* name, const render::DescriptorHeapStatistics& heap)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(name);
			ImGui::TableNextColumn();
			ImGui::Text("%u", heap.capacity);
			ImGui::TableNextColumn();
			ImGui::Text("%u", heap.used);
			ImGui::TableNextColumn();
			ImGui::Text("%u", heap.capacity - heap.used);
			ImGui::TableNextColumn();
			ImGui::Text("%u", heap.peak_used);
		};
		draw_heap("RTV", statistics.rtv);
		draw_heap("DSV", statistics.dsv);
		draw_heap("CBV/SRV/UAV (CPU)", statistics.cpu_cbv_srv_uav);
		draw_heap("CBV/SRV/UAV (shader-visible)", statistics.shader_visible_cbv_srv_uav);
		ImGui::EndTable();
	}
	ImGui::Text("Largest shader-visible free range: %u", statistics.largest_shader_visible_free_range);
}


static void drawPointLights(scene::Scene& scene, bool& is_open, bool& pinned)
{
	if (beginPinnableWindow("Point lights", is_open, pinned, ImGuiWindowFlags_AlwaysAutoResize))
	{
		std::vector<scene::PointLight>& lights = scene.getPointLights();
		for (size_t index = 0; index < lights.size(); ++index)
		{
			ImGui::PushID(static_cast<int>(index));
			ImGui::SeparatorText(("Point light " + std::to_string(index + 1)).c_str());
			scene::PointLight& light = lights[index];
			ImGui::Checkbox("Enabled", &light.enabled);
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
			const bool remove = ImGui::Button("Remove");
			ImGui::PopID();
			if (remove)
			{
				lights.erase(lights.begin() + index);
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


void DebugMenu::configureFonts()
{
	ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
	if (atlas.Fonts.empty())
	{
		atlas.AddFontDefault();
	}
	ImFontConfig config;
	config.SizePixels = kProfileStatsFontSize;
	config.OversampleH = 1;
	config.OversampleV = 1;
	config.PixelSnapH = true;
	profile_stats_font_ = atlas.AddFontDefault(&config);
}


bool DebugMenu::hasVisibleInterface() const
{
	return visible_ || directional_light_.isVisible(false) || point_lights_.isVisible(false) ||
		profile_stats_.isVisible(false) || imgui_metrics_.isVisible(false) ||
		std::any_of(pass_windows_.begin(), pass_windows_.end(), [](const WindowState& window) { return window.isVisible(false); });
}


void DebugMenu::recordFrameTime(float seconds, core::TimingStatistics::Clock::time_point now)
{
	if (seconds > 0.0f)
	{
		const float milliseconds = seconds * 1000.0f;
		frame_times_.add(milliseconds, now);
		statistics_->recordFrameTime(milliseconds, now);
	}
}


void DebugMenu::recordCpuTimes(const CpuFrameTimes& times)
{
	statistics_->recordCpuTimes(times);
}


DebugMenu::SceneRequest DebugMenu::draw(scene::Scene& scene, render::IRenderer& renderer)
{
	SceneRequest scene_request;
	const float menu_height = visible_ ? drawMenuBar(scene, renderer, scene_request) : 0.0f;
	const render::RenderSettings& render_settings = renderer.getRenderSettings();
	if (directional_light_.isVisible(visible_))
	{
		if (beginPinnableWindow("Directional light", directional_light_.open, directional_light_.pinned, ImGuiWindowFlags_AlwaysAutoResize))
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
		drawPointLights(scene, point_lights_.open, point_lights_.pinned);
		point_lights_.pinned &= point_lights_.open;
	}
#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
	const bool show_pass_timings = std::any_of(pass_windows_.begin(), pass_windows_.end(),
		[this](const WindowState& window) { return window.isVisible(visible_); });
	core::Profiler::Snapshot timings = show_pass_timings ? core::Profiler::getSnapshot() : core::Profiler::Snapshot{};
#endif
	for (size_t index = 0; index < pass_windows_.size(); ++index)
	{
		WindowState& window = pass_windows_[index];
		if (!window.isVisible(visible_))
		{
			continue;
		}
		const PassControls& pass = kPasses[index];
#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
		drawPassWindow(pass, scene, renderer, window.open, window.pinned, timings);
#else
		drawPassWindow(pass, scene, renderer, window.open, window.pinned);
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
		ImGui::PushFont(profile_stats_font_);
		if (beginPinnableWindow("Profile Stats", profile_stats_.open, profile_stats_.pinned, flags))
		{
			statistics_->update(render_device_);
			if (!advanced)
			{
				statistics_->drawSimple(render_device_, frame_times_.getAverage());
			}
			else
			{
				statistics_->drawAdvancedSummary(frame_times_, render_settings.render_width, render_settings.render_height);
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
							statistics_->drawAdvancedMemory(render_device_);
							ImGui::SeparatorText("CPU allocations for GPU resources");
							drawDebugStats(core::DebugStats::getSnapshot(), true);
						}
						ImGui::EndChild();
						ImGui::EndTabItem();
					}
					if (ImGui::BeginTabItem("Counters"))
					{
						if (ImGui::BeginChild("Counter details"))
						{
							ImGui::SeparatorText("Descriptor heaps");
							drawDescriptorStatistics(render_device_.getDescriptorStatistics());
							ImGui::SeparatorText("Engine counters");
							drawDebugStats(core::DebugStats::getSnapshot(), false);
						}
						ImGui::EndChild();
						ImGui::EndTabItem();
					}
#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
					if (ImGui::BeginTabItem("Timing Trees"))
					{
						if (ImGui::BeginChild("Timing trees"))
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
		imgui_metrics_.pinned &= imgui_metrics_.open;
	}
	return scene_request;
}


DebugMenu::~DebugMenu() = default;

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

			if (ImGui::BeginMenu("Passes"))
			{
				for (size_t index = 0; index < pass_windows_.size(); ++index)
				{
					pass_windows_[index].drawMenuItem(kPasses[index].name);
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
					if (ImGui::MenuItem(view.label, nullptr, render_settings.debug_view == view.mode))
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
			if (ImGui::MenuItem("Pause when unfocused", nullptr, pause_on_focus_lost_))
			{
				pause_on_focus_lost_ = !pause_on_focus_lost_;
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Tools"))
		{
			imgui_metrics_.drawMenuItem("ImGui Metrics");
			ImGui::MenuItem("Pin ImGui Metrics", nullptr, &imgui_metrics_.pinned, imgui_metrics_.open);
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
