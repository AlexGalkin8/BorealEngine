#pragma once

#include <engine/math/vector.h>

#include <array>
#include <cstdint>
#include <memory>


namespace render {

class IBuffer;
class ICommandList;
class IPipelineState;
class IPipelineStateManager;


// One world-space AABB per draw candidate. Half-extents are nonnegative.
struct GpuCullingAABB
{
	math::Vector3 center{};
	math::Vector3 half_extents{};
};

using GpuCullingFrustum = std::array<math::Vector4, 6>;


class GpuCullingPass final
{
public:
	static std::unique_ptr<GpuCullingPass> create(IPipelineStateManager& pipeline_state_manager);

	// Planes point inward and use world space (dot(normal, position) + offset >= 0), with unit-length normals.
	// Bind AABBs as a structured SRV, indices as a structured uint UAV, and the count as a one-element typed uint UAV.
	// Reads and writes of these buffers must be synchronized with this pass by the caller.
	// The pass resets the count, including for empty input. Only the first visible_count[0] indices are valid, in unspecified order.
	void execute(ICommandList& commands, const IBuffer& bounds, IBuffer& visible_indices, IBuffer& visible_count,
		const GpuCullingFrustum& frustum, uint32_t candidate_count) const;

private:
	explicit GpuCullingPass(IPipelineState& pipeline_state);

private:
	IPipelineState& pipeline_state_;
};

}  // namespace render
