#include "debugmenu.h"

#include <engine/core/utility/debugstats.h>
#include <engine/core/utility/utility.h>
#include <engine/render/debug/viewportguides.h>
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
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <format>
#include <span>
#include <string_view>
#include <utility>

#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")


namespace engine {

static constexpr double kBytesPerMiB = 1024.0 * 1024.0;
static constexpr double kBytesPerGiB = 1024.0 * kBytesPerMiB;
static constexpr float kTimingBarMinScaleMs = 5.0f;
static constexpr float kTimingScaleHeadroom = 1.25f;
static constexpr float kProfileStatsFontSize = 16.0f;
static constexpr ImVec4 kNormalMetricColor(0.53f, 0.84f, 0.74f, 1.0f);
static constexpr ImVec4 kElevatedMetricColor(0.99f, 0.75f, 0.38f, 1.0f);
static constexpr ImVec4 kCriticalMetricColor(0.97f, 0.49f, 0.42f, 1.0f);
static constexpr char kDebugLayoutSettingsType[] = "BorealDebug";
static constexpr char kProfileModeSettingsName[] = "Profile Stats Mode";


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


static void drawTimingRows(const std::vector<TimingNode>& nodes, core::TimingStatistics::Clock::time_point now)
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
		const ImGuiTreeNodeFlags leaf_flags = is_leaf ? ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen : ImGuiTreeNodeFlags_None;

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
		const bool expanded = ImGui::TreeNodeEx(node.name.c_str(), leaf_flags | ImGuiTreeNodeFlags_SpanAvailWidth);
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
	constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV;
	if (ImGui::BeginTable("Timing zones", 4, kFlags))
	{
		const float time_column_width = ImGui::CalcTextSize("00000.000").x;
		ImGui::TableSetupColumn("Zone", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_IndentEnable);
		ImGui::TableSetupColumn("Last (ms)", ImGuiTableColumnFlags_WidthFixed, time_column_width);
		ImGui::TableSetupColumn("Avg (ms)", ImGuiTableColumnFlags_WidthFixed, time_column_width);
		ImGui::TableSetupColumn("Peak (ms)", ImGuiTableColumnFlags_WidthFixed, time_column_width);
		ImGui::TableHeadersRow();
		drawTimingRows(root.children, core::TimingStatistics::Clock::now());
		ImGui::EndTable();
	}
}

#endif


using render::RenderPassSettings;

struct PassControls
{
	const char* name;
	bool RenderPassSettings::* enabled;
#ifdef BOREAL_PROFILING
	const char* gpu_path = nullptr;
#endif
};

#ifdef BOREAL_PROFILING
#define PASS_TIMING_PATH(name) , "/Render frame/Deferred renderer/" name
#else
#define PASS_TIMING_PATH(name)
#endif

static constexpr PassControls kPasses[] = {
	{ "GPU mesh culling", &RenderPassSettings::gpu_mesh_culling PASS_TIMING_PATH("GPU mesh culling") },
	{ "GPU sorting", &RenderPassSettings::gpu_sorting },
	{ "Depth prepass", &RenderPassSettings::depth_prepass PASS_TIMING_PATH("Depth prepass") },
	{ "G-buffer", &RenderPassSettings::gbuffer PASS_TIMING_PATH("G-buffer") },
	{ "Directional shadows", &RenderPassSettings::directional_shadows PASS_TIMING_PATH("DirectionalShadow") },
	{ "Point shadows", &RenderPassSettings::point_shadows PASS_TIMING_PATH("PointShadow") },
	{ "SSAO", &RenderPassSettings::ambient_occlusion PASS_TIMING_PATH("Raster SSAO") },
	{ "Point light culling", &RenderPassSettings::tiled_point_lights PASS_TIMING_PATH("Point light culling") },
	{ "Deferred lighting", &RenderPassSettings::deferred_lighting PASS_TIMING_PATH("DeferredLighting") },
	{ "Screen-space global illumination", &RenderPassSettings::screen_space_global_illumination
		PASS_TIMING_PATH("Screen-space global illumination") },
	{ "Point light RSM", &RenderPassSettings::point_light_rsm PASS_TIMING_PATH("Point light RSM") },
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


static bool drawPassSettings(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer, RenderPassSettings& settings)
{
	bool changed = false;
	if (pass.enabled == &RenderPassSettings::gpu_mesh_culling)
	{
		const std::optional<render::GpuMeshCullingStats> stats = settings.gpu_mesh_culling
			? renderer.getGpuMeshCullingStats() : std::nullopt;
		if (stats)
		{
			ImGui::Text("Total instances  %u", stats->total_instances);
			ImGui::Text("Visible instances  %u", stats->visible_instances);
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
		constexpr uint32_t kMinimumStrength = 0;
		changed |= ImGui::SliderScalar("Shadow Strength", ImGuiDataType_U32, &settings.point_shadow_strength_percent,
			&kMinimumStrength, &render::kMaxPointShadowStrengthPercent, "%u%%", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Lower values let more direct point light reach shadowed surfaces.");
	}
	else if (pass.enabled == &RenderPassSettings::ambient_occlusion)
	{
		using render::EAmbientOcclusion;
		int implementation = renderer.getRenderSettings().ambient_occlusion == EAmbientOcclusion::kCompute ? 1 : 0;
		if (ImGui::Combo("Implementation", &implementation, "Raster\0Compute\0"))
		{
			renderer.setAmbientOcclusion(implementation == 1 ? EAmbientOcclusion::kCompute : EAmbientOcclusion::kRaster);
		}
		changed |= drawScreenSpaceNoisePattern(settings.ssao_noise_pattern);
		constexpr uint32_t kSampleCounts[] = { render::kMinSsaoSampleCount, 16, 24, render::kMaxSsaoSampleCount };
		changed |= drawSampleCount("Sample count", settings.ssao_sample_count, kSampleCounts);
		changed |= ImGui::Checkbox("Blur", &settings.ambient_occlusion_blur);
		changed |= ImGui::SliderFloat("Radius", &settings.ssao_radius, 0.05f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		changed |= ImGui::SliderFloat("Power", &settings.ssao_power, 0.5f, 5.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	}
	else if (pass.enabled == &RenderPassSettings::deferred_lighting)
	{
		changed |= ImGui::Checkbox("Specular anti-aliasing", &settings.specular_anti_aliasing);
	}
	else if (pass.enabled == &RenderPassSettings::screen_space_global_illumination)
	{
		changed |= ImGui::Checkbox("Temporal accumulation", &settings.ssgi_temporal);
		changed |= drawScreenSpaceNoisePattern(settings.ssgi_noise_pattern);
		constexpr uint32_t kRayCounts[] = { render::kMinSsgiRayCount, 8, 16, render::kMaxSsgiRayCount };
		changed |= drawSampleCount("Ray count", settings.ssgi_ray_count, kRayCounts);
		changed |= ImGui::DragFloat("Max Trace Distance", &settings.ssgi_max_trace_distance, 0.1f,
			render::kMinSsgiTraceDistance, render::kMaxSsgiTraceDistance, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
	}
	else if (pass.enabled == &RenderPassSettings::point_light_rsm)
	{
		ImGui::TextWrapped("Uses the nearest shadow-casting point lights in PBR mode and replaces SSGI when a capture is available.");
		constexpr uint32_t kMinRsmLights = 1;
		changed |= ImGui::SliderScalar("Max RSM lights", ImGuiDataType_U32, &settings.point_rsm_light_count, &kMinRsmLights,
			&render::kMaxPointRsmLights, "%u", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Limited by the point shadow cubemap budget and by the total sample budget in Fast Gather.");
		changed |= ImGui::Checkbox("Full-resolution reference", &settings.point_rsm_full_resolution);
		ImGui::SetItemTooltip("Evaluates the entire sample pool of each captured light at full resolution.");
		changed |= ImGui::Checkbox("Bounce visibility", &settings.point_rsm_visibility);
		ImGui::SetItemTooltip("Checks whether opaque imported meshes block bounced light.");

		ImGui::BeginDisabled(settings.point_rsm_full_resolution);
		using render::EPointRsmResolution;
		constexpr std::array kResolutions = { EPointRsmResolution::kFull, EPointRsmResolution::kHalf, EPointRsmResolution::kQuarter };
		const auto selected = std::find(kResolutions.begin(), kResolutions.end(), settings.point_rsm_resolution);
		int resolution = selected == kResolutions.end() ? 1 : static_cast<int>(selected - kResolutions.begin());
		const render::RenderSettings& render_settings = renderer.getRenderSettings();
		char labels[kResolutions.size()][24];
		const char* items[kResolutions.size()];
		for (size_t index = 0; index < kResolutions.size(); ++index)
		{
			const uint32_t divisor = static_cast<uint32_t>(kResolutions[index]);
			const uint32_t width = (render_settings.render_width + divisor - 1) / divisor;
			const uint32_t height = (render_settings.render_height + divisor - 1) / divisor;
			std::snprintf(labels[index], sizeof(labels[index]), "%u x %u", width, height);
			items[index] = labels[index];
		}
		if (ImGui::Combo("Gather resolution", &resolution, items, static_cast<int>(kResolutions.size())))
		{
			settings.point_rsm_resolution = kResolutions[resolution];
			changed = true;
		}
		ImGui::SetItemTooltip("Gather buffer size in pixels for the current render target.");
		constexpr uint32_t kSampleCounts[] = {
			render::kMinPointRsmSampleCount, render::kDefaultPointRsmSampleCount, 16, render::kMaxPointRsmSampleCount };
		changed |= drawSampleCount("Samples per pixel", settings.point_rsm_sample_count, kSampleCounts);
		ImGui::SetItemTooltip("Total Gather samples per pixel, shared across all captured lights.");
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
		ImGui::EndDisabled();
	}
	else if (pass.enabled == &RenderPassSettings::screen_space_reflections)
	{
		changed |= drawScreenSpaceNoisePattern(settings.ssr_noise_pattern);
		constexpr uint32_t kStepCounts[] = { render::kAutoSsrStepCount, render::kMinSsrStepCount, 32, 64, 128, render::kMaxSsrStepCount };
		changed |= drawSampleCount("Trace steps", settings.ssr_step_count, kStepCounts);
		ImGui::SetItemTooltip("Auto uses a 5 cm step. Fixed counts distribute probes over the trace distance.");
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


#ifdef BOREAL_PROFILING

static void drawPassProfile(const char* path, const core::Profiler::Snapshot& timings, bool detailed_timings_enabled)
{
	if (!path)
	{
		ImGui::TextDisabled("No separate GPU timing.");
		return;
	}
	if (!detailed_timings_enabled)
	{
		ImGui::TextDisabled("Detailed timing collection is off.");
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
#ifdef BOREAL_PROFILING
	, const core::Profiler::Snapshot& timings, bool detailed_timings_enabled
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

#ifdef BOREAL_PROFILING
		ImGui::SeparatorText("Profile");
		const bool compute_ssao = pass.enabled == &RenderPassSettings::ambient_occlusion
			&& renderer.getRenderSettings().ambient_occlusion == render::EAmbientOcclusion::kCompute;
		const bool compute_taa = pass.enabled == &RenderPassSettings::taa
			&& renderer.getRenderSettings().taa_implementation == render::ETaaImplementation::kCompute;
		const char* gpu_path = compute_ssao ? "/Render frame/Deferred renderer/Compute SSAO" : pass.gpu_path;
		drawPassProfile(compute_taa ? "/Render frame/Deferred renderer/Postprocess/Compute TAA" : gpu_path, timings, detailed_timings_enabled);
#endif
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
	configureLayout(settings_file_name);
}


bool DebugMenu::hasVisibleInterface() const
{
	return visible_ || directional_light_.isVisible(false) || point_lights_.isVisible(false) ||
		profile_stats_.isVisible(false) || imgui_metrics_.isVisible(false) ||
		std::any_of(pass_windows_.begin(), pass_windows_.end(), [](const WindowState& window) { return window.isVisible(false); });
}


#ifdef BOREAL_PROFILING
bool DebugMenu::shouldCollectDetailedTimings() const
{
#ifdef BOREAL_DEBUG
	return detailed_timings_enabled_;
#else
	return detailed_timings_enabled_ && ((isShowingProfileStats() && timing_trees_visible_) || hasVisiblePassProfile());
#endif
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
#ifdef BOREAL_PROFILING
	const bool show_pass_timings = detailed_timings_enabled_ && hasVisiblePassProfile();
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
#ifdef BOREAL_PROFILING
		drawPassWindow(pass, scene, renderer, window.open, window.pinned, timings, detailed_timings_enabled_);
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
		WindowState& window = *static_cast<WindowState*>(entry);
		if (line == "Open=0" || line == "Open=1")
		{
			window.open = line.back() == '1';
		}
		else if (line == "Pinned=0" || line == "Pinned=1")
		{
			window.pinned = line.back() == '1';
		}
	};
	handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* settings, ImGuiTextBuffer* output)
	{
		const DebugMenu& menu = *static_cast<DebugMenu*>(settings->UserData);
		const auto write_window = [output](const char* name, const WindowState& window)
		{
			output->appendf("[%s][%s]\nOpen=%d\nPinned=%d\n\n", kDebugLayoutSettingsType, name, window.open, window.open && window.pinned);
		};
		write_window("Directional light", menu.directional_light_);
		write_window("Point lights", menu.point_lights_);
		write_window("Profile Stats", menu.profile_stats_);
		write_window("ImGui Metrics", menu.imgui_metrics_);
		for (size_t index = 0; index < menu.pass_windows_.size(); ++index)
		{
			write_window(kPasses[index].name, menu.pass_windows_[index]);
		}
		output->appendf("[%s][%s]\nAdvanced=%d\n\n", kDebugLayoutSettingsType, kProfileModeSettingsName, menu.statistics_->isAdvanced());
	};
	ImGui::AddSettingsHandler(&handler);
	ImGui::GetIO().IniFilename = layout_ini_path_.c_str();
	ImGui::LoadIniSettingsFromDisk(layout_ini_path_.c_str());
}


DebugMenu::WindowState* DebugMenu::findWindowState(std::string_view name)
{
	const std::pair<std::string_view, WindowState*> windows[] = {
		{ "Directional light", &directional_light_ },
		{ "Point lights", &point_lights_ },
		{ "Profile Stats", &profile_stats_ },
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
		if (kPasses[index].name == name)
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
		if (kPasses[index].gpu_path && pass_windows_[index].isVisible(visible_))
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
#ifdef BOREAL_PROFILING
			ImGui::MenuItem("Collect detailed timings", nullptr, &detailed_timings_enabled_);
			ImGui::SetItemTooltip("Collect CPU and GPU zones for Timing Trees and pass profiles.");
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
