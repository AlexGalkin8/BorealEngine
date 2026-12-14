#include "gpucullingpass.hpp"

#include "interface/buffer.h"
#include "interface/commandlist.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>

#include <cmath>
#include <cstddef>


namespace render {

namespace {

constexpr uint32_t kGroupSize = 64; // Match numthreads in gpu_culling.hlsl.
constexpr uint32_t kMaxGroups = 65535;

struct GpuCullingConstants
{
	GpuCullingFrustum frustum;
	uint32_t candidate_count;
};

static_assert(sizeof(GpuCullingAABB) == 6 * sizeof(float));
static_assert(offsetof(GpuCullingAABB, half_extents) == 3 * sizeof(float));
static_assert(sizeof(GpuCullingFrustum) == 24 * sizeof(float));
static_assert(sizeof(GpuCullingConstants) == 25 * sizeof(uint32_t));

}  // namespace


GpuCullingFrustum extractCullingFrustum(const math::Matrix4x4& view_projection)
{
	std::array<math::Vector4, 4> rows;
	for (uint32_t i = 0; i < rows.size(); ++i)
	{
		rows[i] = { view_projection.at(i, 0), view_projection.at(i, 1), view_projection.at(i, 2), view_projection.at(i, 3) };
	}
	// D3D clip depth is [0, w]. The plane test is invariant to plane normalization.
	return { rows[3] + rows[0], rows[3] - rows[0], rows[3] + rows[1], rows[3] - rows[1], rows[2], rows[3] - rows[2] };
}


GpuCullingAABB transformCullingBounds(const GpuCullingAABB& local_bounds, const math::Matrix4x4& world)
{
	const math::Vector3& center = local_bounds.center;
	const math::Vector4 world_center = world * math::Vector4(center.x, center.y, center.z, 1.0f);
	GpuCullingAABB bounds{ { world_center.x, world_center.y, world_center.z }, {} };
	const math::Vector3& extent = local_bounds.half_extents;
	for (uint32_t i = 0; i < 3; ++i)
	{
		bounds.half_extents[i] = std::abs(world.at(i, 0)) * extent.x + std::abs(world.at(i, 1)) * extent.y + std::abs(world.at(i, 2)) * extent.z;
	}
	return bounds;
}


std::unique_ptr<GpuCullingPass> GpuCullingPass::create(IPipelineStateManager& pipeline_state_manager)
{
	ComputePipelineDesc desc = {};
	desc.shader_state.shader_name = "gpu_culling";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 }
	});
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(GpuCullingConstants) / sizeof(uint32_t));
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state != nullptr, "Failed to initialize GPU culling pipeline");
	return std::unique_ptr<GpuCullingPass>(new GpuCullingPass(*pipeline_state));
}


void GpuCullingPass::execute(ICommandList& commands, const IBuffer& bounds, IBuffer& visible_indices, IBuffer& visible_count,
	const GpuCullingFrustum& frustum, uint32_t candidate_count) const
{
	const IBuffer::Desc& count_desc = visible_count.getDesc();
	ASSERT_MSG_RETURN_VOID((count_desc.usage & EBufferUsage::kUnorderedAccess) != EBufferUsage(0) &&
		(count_desc.usage & EBufferUsage::kTypedUint32) != EBufferUsage(0) && count_desc.size == sizeof(uint32_t),
		"GPU culling requires a one-element typed uint UAV for the visible count");
	ASSERT_MSG_RETURN_VOID(candidate_count <= kGroupSize * kMaxGroups, "GPU culling candidate count exceeds the dispatch limit");

	const IBuffer::Desc& bounds_desc = bounds.getDesc();
	const IBuffer::Desc& indices_desc = visible_indices.getDesc();
	ASSERT_MSG_RETURN_VOID((bounds_desc.usage & EBufferUsage::kStructured) != EBufferUsage(0) &&
		bounds_desc.stride == sizeof(GpuCullingAABB) && bounds_desc.size / sizeof(GpuCullingAABB) >= candidate_count,
		"GPU culling requires one structured AABB per candidate");
	ASSERT_MSG_RETURN_VOID((indices_desc.usage & EBufferUsage::kUnorderedAccess) != EBufferUsage(0) &&
		indices_desc.stride == sizeof(uint32_t) && indices_desc.size / sizeof(uint32_t) >= candidate_count,
		"GPU culling requires space for one writable uint index per candidate");
	ASSERT_MSG_RETURN_VOID(&visible_indices != &visible_count && &bounds != &visible_indices && &bounds != &visible_count,
		"GPU culling bounds, indices and count must use separate buffers");

	if (!commands.clearBufferUavUint(visible_count, 0) || candidate_count == 0)
	{
		return;
	}

	commands.bufferUavBarrier(visible_count);
	const GpuCullingConstants constants = { frustum, candidate_count };
	commands.setPipelineState(pipeline_state_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&bounds), DescriptorResource::bufferUAV(&visible_indices),
		DescriptorResource::bufferUAV(&visible_count) });
	commands.setComputeRoot32BitConstants(1, sizeof(GpuCullingConstants) / sizeof(uint32_t), &constants);
	commands.dispatch((candidate_count + kGroupSize - 1) / kGroupSize, 1, 1);
}


GpuCullingPass::GpuCullingPass(IPipelineState& pipeline_state)
	: pipeline_state_(pipeline_state)
{}

}  // namespace render
