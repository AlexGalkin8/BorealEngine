#include "cpumap.hpp"
#include "../debug/graphinspection.hpp"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <unordered_map>
#include <utility>


namespace engine {

namespace {

constexpr ImU32 kWaitColor = IM_COL32(221, 154, 86, 255);
constexpr ImU32 kScheduleColor = IM_COL32(111, 171, 223, 255);
constexpr size_t kMaxFrameJobs = 32;


float toMilliseconds(core::CpuTimeline::Clock::duration duration)
{
	return std::chrono::duration<float, std::milli>(duration).count();
}


unsigned long long displayId(uint64_t id) { return static_cast<unsigned long long>(id); }


void drawArrow(ImDrawList& draw, ImVec2 from, ImVec2 to, ImU32 color, float scale)
{
	const float dx = to.x - from.x;
	const float dy = to.y - from.y;
	const float length = std::sqrt(dx * dx + dy * dy);
	if (length < 1.0f)
	{
		return;
	}
	const ImVec2 along(dx / length, dy / length);
	const ImVec2 base(to.x - along.x * 6.0f * scale, to.y - along.y * 6.0f * scale);
	const ImVec2 side(-along.y * 3.0f * scale, along.x * 3.0f * scale);
	draw.AddLine(from, base, color, 1.4f * scale);
	draw.AddTriangleFilled(to, ImVec2(base.x + side.x, base.y + side.y), ImVec2(base.x - side.x, base.y - side.y), color);
}

}  // namespace


void CpuMap::draw(PassMapFrameState& state, bool capture_enabled)
{
	drawFrameSelection(state);
	if (state.history.empty()) history_.clear();
	else
	{
		while (!history_.empty() && history_.front()->number < state.history.front().graph.frame_id) history_.pop_front();
		for (const auto& entry : state.history)
		{
			if (entry.cpu && (history_.empty() || entry.cpu->number > history_.back()->number))
				history_.push_back(std::make_shared<FrameSample>(summarizeFrame(*entry.cpu)));
		}
	}
	if (!state.baseline || !state.baseline->cpu) baseline_.reset();
	else if (!baseline_ || baseline_->number != state.baseline->cpu->number)
		baseline_ = std::make_shared<FrameSample>(summarizeFrame(*state.baseline->cpu));

	if (state.frozen && !state.frozen->cpu)
	{
		ImGui::TextDisabled("CPU data unavailable for this frame.");
		return;
	}
	if (history_.empty())
	{
		ImGui::TextDisabled("%s", capture_enabled ? "Waiting for a completed frame." : "Enable detailed timings to capture CPU frames.");
		return;
	}
	if (state.frozen && (!isFrozen() || frozen_frame_->number != state.frozen->cpu->number))
		selectFrame(std::make_shared<FrameSample>(summarizeFrame(*state.frozen->cpu)));
	if (!state.frozen && isFrozen())
	{
		frozen_frame_.reset();
		selected_job_id_ = 0;
		show_job_details_ = false;
	}
	drawHistory();
	const FrameSample& frame = *(isFrozen() ? frozen_frame_ : history_.back());
	const auto entry = std::ranges::find_if(state.history, [&](const auto& item) { return item.graph.frame_id == frame.number; });
	if (entry != state.history.end() && entry->cpu) drawThreadActivity(*entry->cpu, state.baseline ? state.baseline->cpu.get() : nullptr);
	if (frame.truncated || (baseline_ && baseline_->truncated))
	{
		ImGui::TextDisabled("Capture limit reached in %s frame.", frame.truncated ? "selected" : "reference");
	}

	const JobSample* job = findSelectedJob(frame);
	drawMap(frame, job);
	drawDetails(frame, job);
	if (isFrozen() && entry != state.history.end() && (!state.frozen || state.frozen->graph.frame_id != frame.number))
		state.frozen = *entry;
}


CpuMap::FrameSample CpuMap::summarizeFrame(const core::CpuTimeline::Frame& frame)
{
	using Timeline = core::CpuTimeline;
	using EZoneKind = Timeline::EZoneKind;
	struct StageInterval
	{
		EStage stage;
		Timeline::Clock::time_point begin;
		Timeline::Clock::time_point end;
	};
	struct ScopeInstance
	{
		ScopeSample* sample;
		Timeline::Clock::time_point end;
	};
	static constexpr std::pair<std::string_view, EStage> kStageScopes[] = {
		{ "Update scene transition", EStage::kUpdate }, { "Update input", EStage::kUpdate }, { "Game update", EStage::kUpdate },
		{ "Build debug UI", EStage::kBuildUi }, { "Scene update", EStage::kSceneUpdate }, { "Render frame", EStage::kRender },
		{ "Draw debug UI", EStage::kDrawUi }, { "Present", EStage::kPresent }
	};

	FrameSample sample{};
	sample.number = frame.number;
	sample.duration_ms = toMilliseconds(frame.end - frame.begin);
	sample.truncated = frame.truncated;
	if (frame.tracks.empty())
	{
		return sample;
	}

	const Timeline::Track& main = frame.tracks.front();
	std::vector<StageInterval> intervals;
	intervals.reserve(std::size(kStageScopes));
	std::vector<ScopeInstance> parents;
	for (const Timeline::Zone& zone : main.zones)
	{
		if (zone.kind != EZoneKind::kScope || zone.depth == 0)
		{
			continue;
		}
		const float duration_ms = toMilliseconds(zone.end - zone.begin);
		std::vector<ScopeSample>* siblings = nullptr;
		if (zone.depth == 1)
		{
			parents.clear();
			const auto scope = std::ranges::find(kStageScopes, zone.name, &std::pair<std::string_view, EStage>::first);
			if (scope == std::end(kStageScopes))
			{
				continue;
			}
			StageSample& stage = sample.stages[static_cast<size_t>(scope->second)];
			stage.duration_ms += duration_ms;
			stage.captured = true;
			intervals.push_back({ scope->second, zone.begin, zone.end });
			siblings = &stage.scopes;
		}
		else
		{
			const size_t parent_count = zone.depth - 1;
			parents.resize(std::min(parents.size(), parent_count));
			if (parents.size() != parent_count || zone.end > parents.back().end)
			{
				continue;
			}
			siblings = &parents.back().sample->children;
		}

		const auto found = std::ranges::find(*siblings, zone.name, &ScopeSample::name);
		ScopeSample& scope = found == siblings->end() ? siblings->emplace_back() : *found;
		if (scope.calls == 0)
		{
			scope.name = zone.name;
		}
		scope.duration_ms += duration_ms;
		++scope.calls;
		parents.push_back({ &scope, zone.end });
	}

	const auto find_stage = [&intervals](Timeline::Clock::time_point time)
	{
		const auto interval = std::ranges::find_if(intervals, [time](const StageInterval& interval)
		{
			return interval.begin <= time && time < interval.end;
		});
		return interval != intervals.end() ? interval->stage : EStage::kCount;
	};
	std::unordered_map<uint64_t, size_t> job_indices;
	for (const Timeline::Track& track : frame.tracks)
	{
		for (const Timeline::Zone& zone : track.zones)
		{
			if (zone.kind == EZoneKind::kScope || zone.job_id == 0)
			{
				continue;
			}
			const auto [entry, inserted] = job_indices.try_emplace(zone.job_id, sample.jobs.size());
			if (inserted)
			{
				JobSample& job = sample.jobs.emplace_back();
				job.id = zone.job_id;
				job.name = zone.name;
			}
			JobSample& job = sample.jobs[entry->second];
			const float begin_ms = toMilliseconds(zone.begin - frame.begin);
			const float end_ms = toMilliseconds(zone.end - frame.begin);
			switch (zone.kind)
			{
			case EZoneKind::kJobScheduled:
				job.scheduled_ms = begin_ms;
				job.scheduled_by = track.name;
				job.submit_stage = &track == &main ? find_stage(zone.begin) : EStage::kCount;
				break;
			case EZoneKind::kJobExecution:
				job.run_begin_ms = begin_ms;
				job.run_end_ms = end_ms;
				job.executed_by = track.name;
				break;
			case EZoneKind::kJobWait:
				if (&track == &main)
				{
					job.wait_begin_ms = begin_ms;
					job.wait_end_ms = end_ms;
					job.wait_stage = find_stage(zone.begin);
					const float duration_ms = end_ms - begin_ms;
					sample.wait_ms += duration_ms;
					if (job.wait_stage != EStage::kCount)
					{
						sample.stages[static_cast<size_t>(job.wait_stage)].wait_ms += duration_ms;
					}
				}
				break;
			case EZoneKind::kScope:
				break;
			}
		}
	}

	const auto job_priority = [](const JobSample& left, const JobSample& right)
	{
		const float left_wait = left.wait_end_ms - left.wait_begin_ms;
		const float right_wait = right.wait_end_ms - right.wait_begin_ms;
		return left_wait == right_wait ? left.id < right.id : left_wait > right_wait;
	};
	const size_t keep = std::min(sample.jobs.size(), kMaxFrameJobs);
	std::partial_sort(sample.jobs.begin(), sample.jobs.begin() + keep, sample.jobs.end(), job_priority);
	sample.jobs.resize(keep);
	if (sample.jobs.capacity() > kMaxFrameJobs)
	{
		sample.jobs.shrink_to_fit();
	}
	return sample;
}


CpuMap::EStage CpuMap::mostIncreasedStage(const FrameSample& frame) const
{
	if (!baseline_ || frame.truncated || baseline_->truncated)
	{
		return EStage::kCount;
	}
	EStage result = EStage::kCount;
	float largest_ms = 0.005f;
	for (size_t index = 0; index < kStageCount; ++index)
	{
		const StageSample& stage = frame.stages[index];
		const StageSample& reference = baseline_->stages[index];
		if (stage.captured && reference.captured && stage.duration_ms - reference.duration_ms > largest_ms)
		{
			largest_ms = stage.duration_ms - reference.duration_ms;
			result = static_cast<EStage>(index);
		}
	}
	return result;
}


const CpuMap::JobSample* CpuMap::findSelectedJob(const FrameSample& frame) const
{
	const auto selected = std::ranges::find(frame.jobs, selected_job_id_, &JobSample::id);
	if (selected != frame.jobs.end())
	{
		return &*selected;
	}
	const auto relevant = std::ranges::find_if(frame.jobs, [this](const JobSample& job)
	{
		return job.wait_stage == focused_stage_ || job.submit_stage == focused_stage_;
	});
	if (relevant != frame.jobs.end())
	{
		return &*relevant;
	}
	return frame.jobs.empty() ? nullptr : &frame.jobs.front();
}


void CpuMap::selectFrame(const std::shared_ptr<const FrameSample>& frame)
{
	frozen_frame_ = frame;
	const EStage largest = mostIncreasedStage(*frame);
	if (largest != EStage::kCount)
	{
		focused_stage_ = largest;
	}
	selected_job_id_ = 0;
	show_job_details_ = false;
}


void CpuMap::selectJob(const JobSample& job)
{
	if (!isFrozen())
	{
		frozen_frame_ = history_.back();
	}
	selected_job_id_ = job.id;
	show_job_details_ = true;
}


void CpuMap::drawHistory()
{
	ImGui::TextUnformatted("Frame history");
	ImGui::SameLine();
	ImGui::TextDisabled(" | ");
	ImGui::SameLine();
	ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kWaitColor), "Main Thread job wait");

	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const ImVec2 size(std::max(1.0f, ImGui::GetContentRegionAvail().x), ImGui::GetFrameHeight() * 2.5f);
	ImGui::InvisibleButton("Frame history", size);
	const bool clicked = ImGui::IsItemClicked();
	const float slot_width = size.x / static_cast<float>(history_.size());
	const float mouse_x = std::clamp(ImGui::GetIO().MousePos.x - origin.x, 0.0f, size.x);
	const size_t hovered_index = std::min(static_cast<size_t>(mouse_x / slot_width), history_.size() - 1);
	if (clicked)
	{
		selectFrame(history_[hovered_index]);
	}
	const float maximum_ms = (*std::ranges::max_element(history_, {}, [](const auto& frame)
	{
		return frame->duration_ms;
	}))->duration_ms;
	const FrameSample& current = *(isFrozen() ? frozen_frame_ : history_.back());
	const float bottom = origin.y + size.y;
	const float marker_height = ImGui::GetTextLineHeight();
	ImDrawList& draw = *ImGui::GetWindowDrawList();
	draw.AddRectFilled(origin, ImVec2(origin.x + size.x, bottom), ImGui::GetColorU32(ImGuiCol_ChildBg));
	for (size_t index = 0; index < history_.size(); ++index)
	{
		const FrameSample& frame = *history_[index];
		const float x = origin.x + static_cast<float>(index) * slot_width;
		const float right = x + slot_width * 0.85f;
		const float plot_height = size.y - marker_height - 2.0f;
		const float height = plot_height * frame.duration_ms / std::max(0.01f, maximum_ms);
		const float wait = plot_height * std::min(frame.wait_ms, frame.duration_ms) / std::max(0.01f, maximum_ms);
		const bool selected = frame.number == current.number;
		const bool reference = baseline_ && frame.number == baseline_->number;
		const ImGuiCol color = selected ? ImGuiCol_CheckMark : ImGuiCol_ButtonHovered;
		draw.AddRectFilled(ImVec2(x, bottom - height), ImVec2(right, bottom), ImGui::GetColorU32(color));
		if (wait > 0.0f)
		{
			draw.AddRectFilled(ImVec2(x, bottom - wait), ImVec2(right, bottom), kWaitColor);
		}
		if (reference || selected)
		{
			const ImU32 mark = ImGui::GetColorU32(reference && !selected ? ImGuiCol_Text : ImGuiCol_CheckMark);
			draw.AddRectFilled(ImVec2(x, bottom - height - 4.0f), ImVec2(right, bottom - height - 2.0f), mark);
			if (slot_width >= ImGui::CalcTextSize("A/B").x)
			{
				const char* label = reference ? (selected ? "A/B" : "A") : "B";
				const float label_x = (x + right - ImGui::CalcTextSize(label).x) * 0.5f;
				draw.AddText(ImVec2(std::max(origin.x, label_x), origin.y), mark, label);
			}
		}
	}
	if (ImGui::IsItemHovered())
	{
		const FrameSample& frame = *history_[hovered_index];
		ImGui::SetItemTooltip("Frame #%llu | %.2f ms\nMain Thread job wait %.2f ms", displayId(frame.number), frame.duration_ms, frame.wait_ms);
	}
}


void CpuMap::drawMap(const FrameSample& frame, const JobSample* job)
{
	const float scale = ImGui::GetFontSize() / 13.0f;
	const float line_height = ImGui::GetTextLineHeight();
	const float graph_height = line_height * 13.0f;
	constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_HorizontalScrollbar;
	if (ImGui::BeginChild("CPU dependency map", ImVec2(0.0f, graph_height + ImGui::GetStyle().ScrollbarSize), ImGuiChildFlags_Borders, kFlags))
	{
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const float width = std::max(ImGui::GetContentRegionAvail().x, 680.0f * scale);
		const float gap = 16.0f * scale;
		const float node_width = (width - 2.0f * gap - static_cast<float>(kStageCount - 1) * gap) / static_cast<float>(kStageCount);
		const float top = origin.y + line_height * 1.6f;
		const float card_height = line_height * 3.7f;
		const float job_top = top + card_height + line_height * 3.7f;
		const float padding = 6.0f * scale;
		const EStage largest = mostIncreasedStage(frame);
		ImDrawList& draw = *ImGui::GetWindowDrawList();
		const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
		const ImU32 subdued = ImGui::GetColorU32(ImGuiCol_TextDisabled);
		const auto node_x = [&](size_t index) { return origin.x + gap + static_cast<float>(index) * (node_width + gap); };
		const auto stage_center = [&](EStage stage) { return node_x(static_cast<size_t>(stage)) + node_width * 0.5f; };
		const auto draw_card = [&](const char* id, ImVec2 position, float card_width, bool focused, bool increased)
		{
			ImGui::SetCursorScreenPos(position);
			const bool clicked = ImGui::InvisibleButton(id, ImVec2(card_width, card_height));
			const ImU32 border = increased ? kWaitColor : ImGui::GetColorU32(focused ? ImGuiCol_CheckMark : ImGuiCol_Border);
			const ImVec2 end(position.x + card_width, position.y + card_height);
			draw.AddRectFilled(position, end, ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 4.0f);
			draw.AddRect(position, end, border, 4.0f);
			return clicked;
		};

		draw.AddText(ImVec2(node_x(0), origin.y), subdued, "Main Thread");
		for (size_t index = 0; index < kStageCount; ++index)
		{
			const EStage stage_id = static_cast<EStage>(index);
			const ImVec2 position(node_x(index), top);
			const float content_x = position.x + padding;
			if (draw_card(kStageNames[index], position, node_width, !show_job_details_ && focused_stage_ == stage_id, largest == stage_id))
			{
				show_stage_scopes_ = !show_stage_scopes_ || show_job_details_ || focused_stage_ != stage_id;
				focused_stage_ = stage_id;
				selected_job_id_ = 0;
				show_job_details_ = false;
			}
			const bool scopes_open = show_stage_scopes_ && !show_job_details_ && focused_stage_ == stage_id;
			ImGui::SetItemTooltip("%s nested CPU scopes", scopes_open ? "Hide" : "Show");
			draw.PushClipRect(position, ImVec2(position.x + node_width - 2.0f, top + card_height), true);
			draw.AddText(ImVec2(content_x, top + padding), text, kStageNames[index]);
			char value[32];
			const StageSample& stage = frame.stages[index];
			if (stage.captured)
			{
				std::snprintf(value, sizeof(value), "%.2f ms", stage.duration_ms);
				draw.AddText(ImVec2(content_x, top + padding + line_height), text, value);
				if (baseline_ && baseline_->stages[index].captured && !frame.truncated && !baseline_->truncated)
				{
					const float difference = stage.duration_ms - baseline_->stages[index].duration_ms;
					std::snprintf(value, sizeof(value), "%+.2f ms", difference);
					draw.AddText(ImVec2(content_x, top + padding + 2.0f * line_height), difference > 0.0f ? kWaitColor : subdued, value);
				}
			}
			else
			{
				draw.AddText(ImVec2(content_x, top + padding + line_height), subdued, "--");
			}
			draw.PopClipRect();
			if (index + 1 < kStageCount)
			{
				const float y = top + card_height * 0.5f;
				drawArrow(draw, ImVec2(position.x + node_width + 2.0f, y), ImVec2(node_x(index + 1) - 2.0f, y), subdued, scale);
			}
		}

		draw.AddText(ImVec2(node_x(0), job_top - line_height * 1.3f), subdued, "Job Workers");
		if (job)
		{
			const bool scheduled = job->submit_stage != EStage::kCount;
			const bool waited = job->wait_stage != EStage::kCount;
			const float worker_width = node_width * 2.0f;
			const float job_x = origin.x + (width - worker_width) * 0.5f;
			const ImVec2 position(job_x, job_top);
			const bool same_stage = scheduled && waited && job->submit_stage == job->wait_stage;
			const auto draw_connection = [&](const char* label, EStage stage, float job_port, ImU32 color, bool upward)
			{
				const float stage_offset = same_stage ? (upward ? padding : -padding) : 0.0f;
				const ImVec2 main_port(stage_center(stage) + stage_offset, top + card_height + 1.0f);
				const ImVec2 worker_port(job_x + job_port * worker_width, job_top - 2.0f);
				drawArrow(draw, upward ? worker_port : main_port, upward ? main_port : worker_port, color, scale);
				const float button_width = ImGui::CalcTextSize(label, nullptr, true).x + 2.0f * ImGui::GetStyle().FramePadding.x;
				const float middle_x = (main_port.x + worker_port.x - button_width) * 0.5f;
				const float weight = upward && scheduled ? 0.64f : 0.30f;
				ImGui::SetCursorScreenPos(ImVec2(middle_x, main_port.y + (worker_port.y - main_port.y) * weight - line_height * 0.5f));
				const bool pressed = ImGui::SmallButton(label);
				if (pressed || ImGui::IsItemClicked())
				{
					selectJob(*job);
				}
			};
			char job_id[24];
			std::snprintf(job_id, sizeof(job_id), "%llu", displayId(job->id));
			ImGui::PushID(job_id);
			if (scheduled)
			{
				draw_connection("Scheduled", job->submit_stage, waited ? 0.26f : 0.5f, kScheduleColor, false);
			}
			if (waited)
			{
				char label[40];
				std::snprintf(label, sizeof(label), "Wait %.2f ms###Wait", job->wait_end_ms - job->wait_begin_ms);
				draw_connection(label, job->wait_stage, scheduled ? 0.74f : 0.5f, kWaitColor, true);
			}
			if (draw_card("Job node", position, worker_width, show_job_details_, false))
			{
				selectJob(*job);
			}
			ImGui::SetItemTooltip("%s", job->name.c_str());
			ImGui::PopID();
			draw.PushClipRect(position, ImVec2(job_x + worker_width - padding, job_top + card_height), true);
			draw.AddText(ImVec2(job_x + padding, job_top + padding), text, job->name.c_str());
			char summary[72];
			const char* worker = job->executed_by.empty() ? "Execution not captured" : job->executed_by.c_str();
			draw.AddText(ImVec2(job_x + padding, job_top + padding + line_height), subdued, worker);
			if (job->run_begin_ms >= 0.0f)
			{
				std::snprintf(summary, sizeof(summary), "Job #%llu  %.2f ms", displayId(job->id), job->run_end_ms - job->run_begin_ms);
			}
			else
			{
				std::snprintf(summary, sizeof(summary), "Job #%llu", displayId(job->id));
			}
			draw.AddText(ImVec2(job_x + padding, job_top + padding + 2.0f * line_height), text, summary);
			draw.PopClipRect();
		}
		else
		{
			draw.AddText(ImVec2(node_x(0), job_top + padding), subdued, "No recorded JobManager events");
		}
		ImGui::SetCursorScreenPos(ImVec2(origin.x, job_top + card_height));
		ImGui::Dummy(ImVec2(width, 2.0f * scale));
	}
	ImGui::EndChild();
}


void CpuMap::drawDetails(const FrameSample& frame, const JobSample* job)
{
	if (job && frame.jobs.size() > 1)
	{
		ImGui::SetNextItemWidth(ImGui::GetFontSize() * 20.0f);
		if (ImGui::BeginCombo("Job", job->name.c_str()))
		{
			for (const JobSample& candidate : frame.jobs)
			{
				char name[160];
				std::snprintf(name, sizeof(name), "#%llu  %s", displayId(candidate.id), candidate.name.c_str());
				if (ImGui::Selectable(name, job->id == candidate.id))
				{
					selectJob(candidate);
				}
			}
			ImGui::EndCombo();
		}
	}
	if (show_job_details_ && job)
	{
		ImGui::Text("Job #%llu | %s", displayId(job->id), job->name.c_str());
		if (job->scheduled_ms >= 0.0f)
		{
			ImGui::TextDisabled("Scheduled on %s at %.2f ms", job->scheduled_by.c_str(), job->scheduled_ms);
		}
		if (job->run_begin_ms >= 0.0f)
		{
			ImGui::TextDisabled("Execution in frame on %s | %.2f - %.2f ms", job->executed_by.c_str(), job->run_begin_ms, job->run_end_ms);
		}
		if (job->wait_begin_ms >= 0.0f)
		{
			ImGui::TextDisabled("Main Thread wait | %.2f - %.2f ms", job->wait_begin_ms, job->wait_end_ms);
		}
		return;
	}

	const size_t index = static_cast<size_t>(focused_stage_);
	const StageSample& stage = frame.stages[index];
	if (!stage.captured)
	{
		ImGui::TextDisabled("%s | No recorded scope", kStageNames[index]);
	}
	else
	{
		ImGui::Text("%s | %.2f ms", kStageNames[index], stage.duration_ms);
		const float outside_wait_ms = std::max(0.0f, stage.duration_ms - stage.wait_ms);
		if (baseline_ && baseline_->stages[index].captured && !frame.truncated && !baseline_->truncated)
		{
			const StageSample& reference = baseline_->stages[index];
			const float reference_outside_wait_ms = std::max(0.0f, reference.duration_ms - reference.wait_ms);
			ImGui::TextDisabled("Job wait %.2f ms (%+.2f)  |  Outside job wait %.2f ms (%+.2f)",
				stage.wait_ms, stage.wait_ms - reference.wait_ms, outside_wait_ms, outside_wait_ms - reference_outside_wait_ms);
		}
		else
		{
			ImGui::TextDisabled("Job wait %.2f ms  |  Outside job wait %.2f ms", stage.wait_ms, outside_wait_ms);
		}
	}
	if (show_stage_scopes_)
	{
		drawScopeDetails(frame, index);
	}
}


void CpuMap::drawScopeDetails(const FrameSample& frame, size_t stage_index) const
{
	const std::span<const ScopeSample> scopes = frame.stages[stage_index].scopes;
	const std::span<const ScopeSample> reference = baseline_ ? std::span<const ScopeSample>(baseline_->stages[stage_index].scopes)
		: std::span<const ScopeSample>{};
	if (scopes.empty() && reference.empty())
	{
		ImGui::TextDisabled("No CPU scopes recorded for this stage.");
		return;
	}

	ImGui::PushID(kStageNames[stage_index]);
	constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;
	if (ImGui::BeginTable("CPU scope timings", baseline_ ? 4 : 2, kFlags))
	{
		const float value_width = ImGui::GetFontSize() * 6.5f;
		ImGui::TableSetupColumn("Scope", ImGuiTableColumnFlags_WidthStretch);
		if (baseline_)
		{
			ImGui::TableSetupColumn("A (ms)", ImGuiTableColumnFlags_WidthFixed, value_width);
		}
		ImGui::TableSetupColumn("B (ms)", ImGuiTableColumnFlags_WidthFixed, value_width);
		if (baseline_)
		{
			ImGui::TableSetupColumn("Delta (ms)", ImGuiTableColumnFlags_WidthFixed, value_width);
		}
		ImGui::TableHeadersRow();
		drawScopeRows(scopes, reference, baseline_ != nullptr, !frame.truncated && (!baseline_ || !baseline_->truncated), 0);
		ImGui::EndTable();
	}
	ImGui::PopID();
}


void CpuMap::drawScopeRows(std::span<const ScopeSample> scopes, std::span<const ScopeSample> reference_scopes,
	bool compare, bool complete, size_t depth)
{
	const auto draw_row = [&](const ScopeSample* scope, const ScopeSample* reference)
	{
		const char* name = scope ? scope->name.c_str() : reference->name.c_str();
		const std::span<const ScopeSample> children = scope ? std::span<const ScopeSample>(scope->children) : std::span<const ScopeSample>{};
		const std::span<const ScopeSample> reference_children = reference ? std::span<const ScopeSample>(reference->children)
			: std::span<const ScopeSample>{};
		const bool has_children = !children.empty() || !reference_children.empty();
		ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth;
		if (!has_children)
		{
			flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
		}
		else if (depth < 2)
		{
			flags |= ImGuiTreeNodeFlags_DefaultOpen;
		}

		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::PushID(name);
		const bool open = ImGui::TreeNodeEx("Scope", flags, "%s", name);
		const unsigned calls = scope ? scope->calls : 0;
		const unsigned reference_calls = reference ? reference->calls : 0;
		if (compare)
		{
			ImGui::SetItemTooltip("Includes child scopes. Calls in A: %u | Calls in B: %u", reference_calls, calls);
			ImGui::TableNextColumn();
			if (reference)
			{
				ImGui::Text("%.3f", reference->duration_ms);
			}
			else
			{
				ImGui::TextDisabled("--");
			}
		}
		else
		{
			ImGui::SetItemTooltip("Includes child scopes. Calls in B: %u", calls);
		}
		ImGui::TableNextColumn();
		if (scope)
		{
			ImGui::Text("%.3f", scope->duration_ms);
		}
		else
		{
			ImGui::TextDisabled("--");
		}
		if (compare)
		{
			ImGui::TableNextColumn();
			if (scope && reference && complete)
			{
				const float delta_ms = scope->duration_ms - reference->duration_ms;
				if (delta_ms >= 0.0005f)
				{
					ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kWaitColor), "%+.3f", delta_ms);
				}
				else
				{
					ImGui::Text("%+.3f", delta_ms);
				}
			}
			else
			{
				ImGui::TextDisabled("--");
			}
		}

		if (has_children && open)
		{
			drawScopeRows(children, reference_children, compare, complete, depth + 1);
			ImGui::TableSetColumnIndex(0);
			ImGui::TreePop();
		}
		ImGui::PopID();
	};

	for (const ScopeSample& scope : scopes)
	{
		const auto reference = std::ranges::find(reference_scopes, scope.name, &ScopeSample::name);
		draw_row(&scope, reference == reference_scopes.end() ? nullptr : &*reference);
	}
	for (const ScopeSample& reference : reference_scopes)
	{
		if (std::ranges::find(scopes, reference.name, &ScopeSample::name) == scopes.end())
		{
			draw_row(nullptr, &reference);
		}
	}
}

}  // namespace engine
