#pragma once

#include "gpucullingpass.hpp"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/utility.h>
#include <engine/render/interface/commandlist.h>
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

	size_t getPipelineVariant() const { return (mirrored ? 2 : 0) + (mesh->double_sided ? 1 : 0); }
};


struct GpuMeshDrawRange
{
	size_t byte_offset = 0;
	uint32_t draw_count = 0;
};

struct GpuGBufferDrawRange
{
	GpuMeshDrawRange commands;
	uint32_t first_batch;
	size_t pipeline_variant;
};


struct GpuMeshDrawSettings
{
	bool sort_depth;
	bool batch_depth;
	bool batch_gbuffer;
};


struct GpuMeshCullingOutput
{
	static constexpr uint32_t kArgumentWords = 5;
	static constexpr uint32_t kArgumentBytes = kArgumentWords * sizeof(uint32_t);

	const IBuffer& transforms;
	const IBuffer& visible_indices;
	const IBuffer& sorted_opaque_indices;
	const IBuffer& arguments;
	std::span<const GpuMeshCullingBatch> batches;
	IBuffer* draw_commands;
	std::array<GpuMeshDrawRange, 4> depth_ranges;
	const IBuffer* gbuffer_materials;
	std::span<const GpuGBufferDrawRange> gbuffer_ranges;
	std::span<const DescriptorResource> gbuffer_textures;
	MeshMotionFrame motion_frame;
	uint32_t opaque_count;
#ifndef BOREAL_DEPLOY
	bool depth_sort_requested;
#endif
};


class GpuMeshCullingPass final : public utility::NonCopyable
{
public:
	static std::unique_ptr<GpuMeshCullingPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	// The output borrows the draw list and frame buffers until this frame is submitted.
	std::optional<GpuMeshCullingOutput> execute(std::span<const StaticMeshDraw> opaque, std::span<const StaticMeshDraw> translucent,
		const math::Matrix4x4& view_projection, const MeshLodView& lod_view, const MeshMotionFrame& motion_frame,
		uint64_t snapshot_version, uint64_t instance_version, std::span<const StaticMeshTransformUpdate> transform_updates,
		const GpuMeshDrawSettings& draw_settings, const ITexture& fallback_depth, const ITexture* occlusion_depth = nullptr);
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
		uint32_t transform_frame;
		GpuCullingAABB bounds;
	};

	struct BatchWork
	{
		uint32_t first_instance;
		uint32_t instance_count;
		uint32_t batch_instance_offset;
		uint32_t batch_index;
		uint32_t lod_count;
	};

	struct BatchLod
	{
		MeshLodRange geometry;
		uint32_t first_visible_instance;
	};

	struct GBufferDraw
	{
		MaterialConstants material;
		uint32_t first_visible_instance;
		std::array<uint32_t, kMeshMaterialTextureCount> textures;
	};

	struct Frame
	{
		uint64_t work_version = 0;
		uint64_t draw_template_version = 0;
		IBuffer* work = nullptr;
		IBuffer* batch_lods = nullptr;
		IBuffer* indices = nullptr;
		IBuffer* sorted_opaque_indices = nullptr;
		IBuffer* depth_sort_scratch = nullptr;
		IBuffer* arguments = nullptr;
		IBuffer* draw_templates = nullptr;
		IBuffer* draw_commands = nullptr;
		IBuffer* gbuffer_materials = nullptr;
		FenceValue fence = 0;
#ifndef BOREAL_DEPLOY
		IBuffer* readback = nullptr;
		uint32_t readback_batch_count = 0;
		uint32_t readback_instance_count = 0;
		bool occlusion_filtered = false;
#endif
	};

	GpuMeshCullingPass(IRenderDevice& render_device, IPipelineState& culling_pipeline, IPipelineState& scatter_pipeline,
		IPipelineState& depth_sort_pipeline, IPipelineState* draw_commands_pipeline);

	void updateOpaqueLayout(std::span<const StaticMeshDraw> draws, uint32_t translucent_count);
	bool buildDrawCommands(ICommandList& commands, Frame& frame);
	void rebuildDrawTemplates(const ICommandList& commands, bool batch_depth, bool batch_gbuffer);
	void appendDepthDrawTemplates(const ICommandList& commands);
	void appendGBufferDrawTemplates(const ICommandList& commands);
	bool sortDepthInstances(ICommandList& commands, Frame& frame, const math::Vector3& view_forward) const;
	bool reserveInstances(size_t size);
	bool uploadInstances(ICommandList& commands, std::span<const StaticMeshDraw> opaque, std::span<const StaticMeshDraw> translucent) const;
	bool scatterTransforms(ICommandList& commands, std::span<const StaticMeshDraw> opaque, std::span<const StaticMeshDraw> translucent,
		std::span<const StaticMeshTransformUpdate> updates, uint32_t frame_index) const;

#ifndef BOREAL_DEPLOY
	void collectStats();
#endif

private:
	IRenderDevice& render_device_;
	IPipelineState& culling_pipeline_;
	IPipelineState& scatter_pipeline_;
	IPipelineState& depth_sort_pipeline_;
	IPipelineState* draw_commands_pipeline_;
	IBuffer* instances_ = nullptr;
	FenceValue instances_fence_ = 0;
	std::vector<std::pair<IBuffer*, FenceValue>> retired_instances_;
	uint64_t uploaded_snapshot_version_ = 0;
	uint64_t uploaded_instance_version_ = 0;
	// Each in-flight frame may use separate depth and G-buffer culling buffers.
	std::array<Frame, 6> frames_;
	Frame* active_frame_ = nullptr;
	Frame* prepass_frame_ = nullptr;
	std::vector<GpuMeshCullingBatch> batches_;
	std::vector<std::pair<const RenderMesh*, bool>> mesh_keys_;
	std::vector<uint32_t> opaque_draw_indices_;
	std::vector<uint32_t> opaque_instance_indices_;
	std::vector<BatchWork> work_;
	std::vector<BatchWork> depth_sort_work_;
	std::vector<BatchLod> batch_lods_;
	std::vector<IndexedGeometryDraw> draw_templates_;
	std::array<GpuMeshDrawRange, 4> depth_ranges_{};
	std::vector<GpuGBufferDrawRange> gbuffer_ranges_;
	std::vector<GBufferDraw> gbuffer_materials_;
	std::vector<DescriptorResource> gbuffer_textures_;
	uint64_t draw_template_version_ = 0;
	uint64_t draw_layout_work_version_ = 0;
	bool batch_depth_ = false;
	bool batch_gbuffer_ = false;
	uint32_t max_batch_size_ = 0;
	uint32_t translucent_count_ = 0;
	uint32_t visible_index_capacity_ = 0;
	uint64_t work_version_ = 1;
	uint64_t snapshot_version_ = 0;
#ifndef BOREAL_DEPLOY
	std::optional<GpuMeshCullingStats> stats_;
	std::vector<uint32_t> readback_words_;
#endif
};

}  // namespace render
