#pragma once

#include "interface/gpuresourcemanager.h"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/utility.h>
#include <engine/render/interface/commandlist.h>

#include <array>
#include <span>
#include <vector>


namespace render {

class IRenderDevice;


struct ShadowDepthPipelines
{
	StaticMeshPipelines opaque;
	StaticMeshPipelines masked;
	StaticMeshPipelines foliage;
	StaticMeshPipelines indirect_opaque;
	StaticMeshPipelines indirect_masked;
};

struct ShadowDrawRange
{
	size_t byte_offset = 0;
	uint32_t draw_count = 0;
};

inline constexpr size_t kShadowRasterizerVariantCount = 4;
inline constexpr size_t kShadowDrawRangeCount = kShadowRasterizerVariantCount * 2;

struct ShadowDrawBatchView
{
	const IBuffer* arguments = nullptr;
	const IBuffer* instances = nullptr;
	std::span<const DescriptorResource> textures;
	std::array<ShadowDrawRange, kShadowDrawRangeCount> ranges{};
	size_t mesh_count = 0;
	const IBuffer* culling_candidates = nullptr;
	uint32_t candidate_count = 0;
	uint32_t argument_count = 0;
};


class ShadowDrawBatch final : public utility::NonCopyable
{
public:
	explicit ShadowDrawBatch(IRenderDevice& render_device);
	~ShadowDrawBatch();

	bool hasCachedBatch(uint64_t version, bool cull_cascades) const;
	ShadowDrawBatchView prepare(ICommandList& commands, std::span<const StaticMeshDraw> draws, uint64_t version, bool cull_cascades);
	void recordSubmission(FenceValue fence);

private:
	struct Frame
	{
		UniqueBuffer arguments;
		UniqueBuffer instances;
		UniqueBuffer culling_candidates;
		std::vector<DescriptorResource> textures;
		std::array<ShadowDrawRange, kShadowDrawRangeCount> ranges{};
		uint64_t version = 0;
		FenceValue last_use = 0;
		uint32_t candidate_count = 0;
		uint32_t argument_count = 0;
		bool ready = false;
		bool culling_requested = false;

		bool matches(uint64_t mesh_version, bool cull_cascades) const
		{
			return ready && version == mesh_version && (!cull_cascades || culling_requested);
		}
	};

private:
	bool upload(ICommandList& commands, Frame& frame, std::span<const StaticMeshDraw> draws, bool cull_cascades);

private:
	IRenderDevice& render_device_;
	std::array<Frame, 3> frames_;
	Frame* active_frame_ = nullptr;
};

bool createShadowDepthPipelines(IPipelineStateManager& pipeline_state_manager, ETextureFormat format, bool supports_texture_tables,
	ShadowDepthPipelines& pipelines);
void drawShadowDepth(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const ShadowDepthPipelines& pipelines, const ShadowDrawBatchView& batch);

}  // namespace render
