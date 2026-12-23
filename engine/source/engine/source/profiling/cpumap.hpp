#pragma once

#include <engine/core/utility/cputimeline.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <string>
#include <vector>


namespace engine {

struct PassMapFrameState;

class CpuMap
{
public:
	bool isFrozen() const { return frozen_frame_ != nullptr; }
	void draw(PassMapFrameState& state, bool capture_enabled);

private:
	enum class EStage { kUpdate, kBuildUi, kSceneUpdate, kRender, kDrawUi, kPresent, kCount };
	static constexpr size_t kStageCount = static_cast<size_t>(EStage::kCount);

	struct ScopeSample
	{
		std::string name;
		std::vector<ScopeSample> children;
		float duration_ms = 0.0f;
		uint32_t calls = 0;
	};

	struct StageSample
	{
		std::vector<ScopeSample> scopes;
		float duration_ms = 0.0f;
		float wait_ms = 0.0f;
		bool captured = false;
	};

	struct JobSample
	{
		uint64_t id = 0;
		std::string name;
		std::string scheduled_by;
		std::string executed_by;
		EStage submit_stage = EStage::kCount;
		EStage wait_stage = EStage::kCount;
		float scheduled_ms = -1.0f;
		float run_begin_ms = -1.0f;
		float run_end_ms = -1.0f;
		float wait_begin_ms = -1.0f;
		float wait_end_ms = -1.0f;
	};

	struct FrameSample
	{
		std::array<StageSample, kStageCount> stages;
		std::vector<JobSample> jobs;
		uint64_t number = 0;
		float duration_ms = 0.0f;
		float wait_ms = 0.0f;
		bool truncated = false;
	};

	static FrameSample summarizeFrame(const core::CpuTimeline::Frame& frame);
	EStage mostIncreasedStage(const FrameSample& frame) const;
	const JobSample* findSelectedJob(const FrameSample& frame) const;
	void selectFrame(const std::shared_ptr<const FrameSample>& frame);
	void selectJob(const JobSample& job);
	void drawHistory();
	void drawMap(const FrameSample& frame, const JobSample* job);
	void drawDetails(const FrameSample& frame, const JobSample* job);
	void drawScopeDetails(const FrameSample& frame, size_t stage_index) const;
	static void drawScopeRows(std::span<const ScopeSample> scopes, std::span<const ScopeSample> reference_scopes,
		bool compare, bool complete, size_t depth);

private:
	static constexpr std::array<const char*, kStageCount> kStageNames = { "Update", "Build UI", "Scene update", "Render", "Draw UI", "Present" };

	std::deque<std::shared_ptr<const FrameSample>> history_;
	std::shared_ptr<const FrameSample> frozen_frame_;
	std::shared_ptr<const FrameSample> baseline_;
	uint64_t selected_job_id_ = 0;
	EStage focused_stage_ = EStage::kRender;
	bool show_job_details_ = false;
	bool show_stage_scopes_ = false;
};

}  // namespace engine
