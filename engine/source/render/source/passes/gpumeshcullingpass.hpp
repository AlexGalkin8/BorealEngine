#pragma once

#include "gpucullingpass.hpp"
#include "staticmeshdraw.hpp"

#include <engine/render/interface/common.h>

#ifndef BOREAL_DEPLOY
#include "renderer.h"
#endif

#include <array>
#include <optional>
#include <span>
#include <utility>
#include <vector>


namespace render {

class IRenderDevice;


struct GpuMeshCullingBatch
{
	const RenderMesh* mesh;
	uint32_t first_instance;
	bool mirrored;
};


struct GpuMeshCullingOutput
{
	static constexpr uint32_t kArgumentWords = 5;
	static constexpr uint32_t kArgumentBytes = kArgumentWords * sizeof(uint32_t);

	const IBuffer& transforms;
	const IBuffer& visible_indices;
	const IBuffer& arguments;
	std::span<const GpuMeshCullingBatch> batches;
	MeshMotionFrame motion_frame;
	std::span<const uint32_t> translucent_order;
	size_t translucent_argument_offset;
	uint32_t translucent_lookup_offset;
};


class GpuMeshCullingPass final
{
public:
	static std::unique_ptr<GpuMeshCullingPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	// The output borrows the draw list and frame buffers until this frame is submitted.
	std::optional<GpuMeshCullingOutput> execute(std::span<const StaticMeshDraw> opaque, std::span<const StaticMeshDraw> translucent,
		const math::Matrix4x4& view, const math::Matrix4x4& view_projection, const MeshMotionFrame& motion_frame, uint64_t snapshot_version);
	void recordSubmission(FenceValue fence);
#ifndef BOREAL_DEPLOY
	std::optional<GpuMeshCullingStats> getStats() const { return stats_; }
	void resetStats();
#endif

	~GpuMeshCullingPass();

private:
	struct Instance
	{
		math::Matrix4x4 world;
		math::Matrix4x4 previous_world;
		uint32_t has_history;
		GpuCullingAABB bounds;
	};

	struct BatchWork
	{
		uint32_t first_instance;
		uint32_t instance_count;
		uint32_t batch_instance_offset;
		uint32_t batch_index;
		uint32_t index_count;
	};

	struct Frame
	{
		IBuffer* instances = nullptr;
		IBuffer* translucent_order = nullptr;
		std::vector<Instance> uploaded_instances;
		std::vector<const RenderMesh*> uploaded_meshes;
		uint64_t work_version = 0;
		uint64_t instance_version = 0;
		uint64_t translucent_order_version = 0;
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

	void updateOpaqueLayout(std::span<const StaticMeshDraw> draws);
	void updateInstances(Frame& frame, std::span<const StaticMeshDraw> opaque, std::span<const StaticMeshDraw> translucent);

#ifndef BOREAL_DEPLOY
	void collectStats();
#endif

private:
	IRenderDevice& render_device_;
	IPipelineState& culling_pipeline_;
	std::array<Frame, 3> frames_;
	Frame* active_frame_ = nullptr;
	std::vector<GpuMeshCullingBatch> batches_;
	std::vector<std::pair<const RenderMesh*, bool>> mesh_keys_;
	std::vector<uint32_t> opaque_draw_indices_;
	std::vector<BatchWork> work_;
	uint64_t work_version_ = 1;
	uint64_t snapshot_version_ = 0;
	uint64_t translucent_order_version_ = 0;
	math::Vector3 translucent_sort_axis_{};
	std::vector<uint32_t> translucent_order_;
#ifndef BOREAL_DEPLOY
	std::optional<GpuMeshCullingStats> stats_;
	std::vector<uint32_t> readback_words_;
#endif
};

}  // namespace render
