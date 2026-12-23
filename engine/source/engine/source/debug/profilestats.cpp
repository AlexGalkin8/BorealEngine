#include "../debugmenu.h"
#include "frametimings.hpp"
#include "graphinspection.hpp"
#include "gpumemorybreakdown.hpp"
#include "passprofile.hpp"
#include "widgets.hpp"
#include <engine/core/utility/debugstats.h>
#include <engine/render/imguibackend.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/renderer.h>
#include <imgui_internal.h>
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <format>
#include <utility>

#pragma comment(lib, "pdh.lib")


namespace engine {

static constexpr double kBytesPerGiB = 1024.0 * kBytesPerMiB;
static constexpr float kTimingBarMinScaleMs = 5.0f;
static constexpr float kTimingScaleHeadroom = 1.25f;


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
				bucket = { latest_frame_bucket_, pending_frame_id_, milliseconds, pending_cpu_times_ };
			}
		}
		for (FrameEvent& event : pending_frame_events_)
		{
			event.bucket_index = latest_frame_bucket_;
			event.frame_number = has_cpu_times ? pending_frame_id_ : 0;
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
		pending_frame_id_ = core::FrameDiagnostics::current();
		cpu_times_pending_ = true;
		++rendered_sample_count_;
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

	void drawAdvancedMemory(render::IRenderDevice& render_device, const render::IRenderer& renderer, const std::string& scene_name)
	{
		const bool mark_baseline = drawProfileButton("Mark Baseline");
		const auto now = std::chrono::steady_clock::now();
		if (mark_baseline || now >= next_cache_sample_)
		{
			cache_stats_ = renderer.getResourceCacheStats();
			allocator_stats_ = render_device.getGpuAllocatorStatistics();
			breakdown_.sample(render_device.getResourceManager());
			next_cache_sample_ = now + std::chrono::milliseconds(250);
		}
		const render::VideoMemoryStatistics video_memory = render_device.getVideoMemoryStatistics();
		std::vector<core::DebugStatSample> allocations = core::DebugStats::getSnapshot();
		std::erase_if(allocations, [](const core::DebugStatSample& stat) { return stat.type != core::EDebugStatType::kMemory; });
		if (mark_baseline)
		{
			process_memory_ = readProcessMemory(GetCurrentProcess());
			breakdown_.markBaseline();
			memory_baseline_ = { process_memory_, video_memory, cache_stats_, allocator_stats_, allocations, scene_name, true };
		}
		ImGui::SetItemTooltip("Save the displayed memory readings for comparison.");
		if (memory_baseline_.marked)
		{
			ImGui::SameLine();
			if (drawProfileButton("Clear Baseline"))
			{
				memory_baseline_ = {};
				breakdown_.clearBaseline();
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

		ImGui::SeparatorText("GPU memory / adapter budgets");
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
		drawAllocatorMemory();
		breakdown_.draw(render_device.getResourceManager(), allocator_stats_.gpu.allocation_bytes);
		drawResourceCache();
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
		render::ResourceCacheStats cache;
		render::GpuAllocatorStatistics allocator;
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
		draw_phase("Render", cpu_render_times_, "Main thread render interval, including any overlap with the next simulation. See Inspection for thread spans.");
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
		drawMemoryMeter("GPU local", local.usage, local.available ? local.budget : 0, bar_left, "Local GPU memory usage relative to the adapter budget.");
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

	void drawResourceCache() const
	{
		ImGui::SeparatorText("Resource Cache");
		ImGui::SetItemTooltip("GPU payload of cached models and unique material textures. Excludes allocation padding and driver overhead.");
		const auto& cache = cache_stats_;
		const auto& baseline = memory_baseline_.cache;
		const bool marked = memory_baseline_.marked;
		if (ImGui::BeginTable("Resource cache", marked ? 6 : 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
		{
			ImGui::TableSetupColumn("Resource", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Count");
			ImGui::TableSetupColumn("Size (MiB)");
			if (marked)
			{
				ImGui::TableSetupColumn("Change (MiB)");
			}
			ImGui::TableSetupColumn("Hits");
			ImGui::TableSetupColumn("Loads");
			ImGui::TableHeadersRow();
			const auto row = [marked](const char* label, uint64_t count, uint64_t bytes, uint64_t previous, uint64_t hits, uint64_t loads)
			{
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(label);
				ImGui::TableNextColumn();
				ImGui::Text("%llu", count);
				ImGui::TableNextColumn();
				drawMemorySize(bytes, true);
				if (marked)
				{
					ImGui::TableNextColumn();
					drawMemoryChange(static_cast<double>(bytes), static_cast<double>(previous), true);
				}
				ImGui::TableNextColumn();
				ImGui::Text("%llu", hits);
				ImGui::TableNextColumn();
				ImGui::Text("%llu", loads);
			};
			row("Models", cache.models, cache.geometry_bytes, baseline.geometry_bytes, cache.model_hits, cache.model_loads);
			row("Textures", cache.textures, cache.texture_bytes, baseline.texture_bytes, cache.texture_hits, cache.texture_uploads);
			ImGui::EndTable();
		}
		ImGui::Text("Total %.2f MiB", (cache.geometry_bytes + cache.texture_bytes) / kBytesPerMiB);
		if (marked)
		{
			ImGui::SameLine();
			drawMemoryChange(static_cast<double>(cache.geometry_bytes + cache.texture_bytes),
				static_cast<double>(baseline.geometry_bytes + baseline.texture_bytes), true);
		}
		ImGui::SameLine();
		ImGui::TextDisabled("  Evicted models: %llu", cache.evictions);
		ImGui::SetItemTooltip("Hits, loads and evictions accumulate over the renderer lifetime. Model hits skip texture lookups.");
	}


	void drawAllocatorMemory() const
	{
		ImGui::SeparatorText("D3D12MA / allocator memory");
		ImGui::SetItemTooltip("Live allocations are part of reserved blocks. Free space includes alignment gaps and retained blocks.");
		const int columns = memory_baseline_.marked ? 7 : 6;
		if (!ImGui::BeginTable("Allocator memory", columns, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
		{
			return;
		}
		ImGui::TableSetupColumn("Heap", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Allocs");
		ImGui::TableSetupColumn("Blocks");
		ImGui::TableSetupColumn("Live MiB");
		if (memory_baseline_.marked)
		{
			ImGui::TableSetupColumn("Delta MiB");
		}
		ImGui::TableSetupColumn("Reserved MiB");
		ImGui::TableSetupColumn("Free MiB");
		ImGui::TableHeadersRow();

		const auto row = [this](const char* name, const render::GpuHeapStatistics& heap, const render::GpuHeapStatistics& baseline)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(name);
			ImGui::TableNextColumn();
			ImGui::Text("%u", heap.allocation_count);
			ImGui::TableNextColumn();
			ImGui::Text("%u", heap.block_count);
			ImGui::TableNextColumn();
			drawMemorySize(heap.allocation_bytes, true);
			if (memory_baseline_.marked)
			{
				ImGui::TableNextColumn();
				drawMemoryChange(static_cast<double>(heap.allocation_bytes), static_cast<double>(baseline.allocation_bytes), true);
			}
			ImGui::TableNextColumn();
			drawMemorySize(heap.block_bytes, true);
			ImGui::TableNextColumn();
			drawMemorySize(heap.block_bytes - heap.allocation_bytes, true);
		};
		const auto& baseline = memory_baseline_.allocator;
		row("Default", allocator_stats_.gpu, baseline.gpu);
		row("Upload", allocator_stats_.upload, baseline.upload);
		row("Readback", allocator_stats_.readback, baseline.readback);
		row("Total", allocator_stats_.total, baseline.total);
		ImGui::EndTable();
	}

	void drawTrackedMemory(const std::vector<core::DebugStatSample>& allocations) const
	{
		ImGui::SeparatorText("CPU asset allocations");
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
		const uint64_t frames = rendered_sample_count_ - previous_rendered_sample_count_;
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
		previous_rendered_sample_count_ = rendered_sample_count_;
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
	core::FrameId pending_frame_id_ = 0;
	int64_t latest_frame_bucket_ = -1;
	int64_t frozen_frame_bucket_ = -1;
	uint64_t last_sample_ms_ = 0;
	uint64_t previous_cpu_ticks_ = 0;
	uint64_t rendered_sample_count_ = 0;
	uint64_t previous_rendered_sample_count_ = 0;
	ProcessMemory process_memory_;
	MemoryBaseline memory_baseline_;
	render::ResourceCacheStats cache_stats_;
	render::GpuAllocatorStatistics allocator_stats_;
	GpuMemoryBreakdown breakdown_;
	std::chrono::steady_clock::time_point next_cache_sample_{};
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


DebugMenu::DebugMenu(render::IRenderDevice& render_device, const std::vector<std::string>& scene_names,
	const std::string& active_scene_name)
	: render_device_(render_device)
	, scene_names_(scene_names)
	, active_scene_name_(active_scene_name)
	, pass_windows_(render::kRenderPassCount)
	, statistics_(std::make_unique<Statistics>(render_device.getAdapterIdentifier()))
{}


DebugMenu::~DebugMenu() = default;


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


bool DebugMenu::isProfileAdvanced() const
{
	return statistics_->isAdvanced();
}


void DebugMenu::setProfileAdvanced(bool advanced)
{
	statistics_->setAdvanced(advanced);
}


void DebugMenu::drawProfileStats(const render::IRenderer& renderer, float menu_height, [[maybe_unused]] DebugFrameTimings& frame)
{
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
				const auto& render_settings = renderer.getRenderSettings();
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
							statistics_->drawAdvancedMemory(render_device_, renderer, active_scene_name_);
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
					if (ImGui::BeginTabItem("Inspection"))
					{
						timing_trees_visible_ = true;
						drawFrameSelection(pass_map_frame_);
						const auto* selected = pass_map_frame_.frozen ? &*pass_map_frame_.frozen :
							pass_map_frame_.history.empty() ? nullptr : &pass_map_frame_.history.back();
						if (selected && selected->cpu)
						{
							drawThreadActivity(*selected->cpu, pass_map_frame_.baseline ? pass_map_frame_.baseline->cpu.get() : nullptr);
							ImGui::SeparatorText("Graph recording");
							drawGraphSchedule(selected->graph.recording);
						}
						else ImGui::TextDisabled("Waiting for CPU capture. Enable detailed timings.");
						ImGui::EndTabItem();
					}
					if (ImGui::BeginTabItem("Timing Trees"))
					{
						if (ImGui::BeginChild("Timing trees"))
						{
							timing_trees_visible_ = true;
							if (detailed_timings_enabled_)
							{
								const auto& timings = frame.get();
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
}

}  // namespace engine
