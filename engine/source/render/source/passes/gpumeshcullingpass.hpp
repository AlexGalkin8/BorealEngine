#pragma once

#include "staticmeshdraw.hpp"

#include <engine/render/interface/common.h>

#ifndef BOREAL_DEPLOY
#include "renderer.h"
#endif

#include <array>
#include <optional>
#include <span>
#include <vector>


namespace render {

class IRenderDevice;


struct GpuMeshCullingBatch
{
	const StaticMeshDraw* representative;
	uint32_t first_instance;
};


struct GpuMeshCullingOutput
{
	static constexpr uint32_t kArgumentWords = 5;
	static constexpr uint32_t kArgumentBytes = kArgumentWords * sizeof(uint32_t);

	const IBuffer& transforms;
	const IBuffer& visible_indices;
	const IBuffer& arguments;
	std::span<const GpuMeshCullingBatch> batches;
};


class GpuMeshCullingPass final
{
public:
	static std::unique_ptr<GpuMeshCullingPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	// The output borrows the draw list and frame buffers until this frame is submitted.
	std::optional<GpuMeshCullingOutput> execute(std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection);
	void recordSubmission(FenceValue fence);
#ifndef BOREAL_DEPLOY
	std::optional<GpuMeshCullingStats> getStats() const { return stats_; }
	void resetStats();
#endif

	~GpuMeshCullingPass();

private:
	struct Frame
	{
		IBuffer* bounds = nullptr;
		IBuffer* transforms = nullptr;
		IBuffer* work = nullptr;
		IBuffer* indices = nullptr;
		IBuffer* arguments = nullptr;
		FenceValue fence = 0;
#ifndef BOREAL_DEPLOY
		IBuffer* readback = nullptr;
		uint32_t readback_batch_count = 0;
		uint32_t readback_instance_count = 0;
#endif
	};

	GpuMeshCullingPass(IRenderDevice& render_device, IPipelineState& culling_pipeline);

#ifndef BOREAL_DEPLOY
	void collectStats();
#endif

private:
	IRenderDevice& render_device_;
	IPipelineState& culling_pipeline_;
	std::array<Frame, 3> frames_;
	Frame* active_frame_ = nullptr;
	std::vector<GpuMeshCullingBatch> batches_;
#ifndef BOREAL_DEPLOY
	std::optional<GpuMeshCullingStats> stats_;
	std::vector<uint32_t> readback_words_;
#endif
};

}  // namespace render
