#pragma once

#include <engine/math/aabb.h>

#include <cstddef>
#include <cstdint>


namespace render {

class D3D12CommandList;
class IBuffer;
class IPipelineState;
class IPipelineStateManager;
class RadeonRaysResources;


class RadeonRaysSorting final
{
public:
	RadeonRaysSorting(IPipelineStateManager& pipeline_state_manager, RadeonRaysResources& buffers);

	void setBounds(const math::AABB& bounds) { bounds_ = bounds; }
	bool hasValidBounds() const { return bounds_.isValid(); }

	// Sorted rays share the compacted buffers and the inverse mapping used by scatterHits.
	bool prepare();
	void sortRays(D3D12CommandList& commands, IBuffer& rays, uint32_t count, size_t ray_offset);

private:
	IPipelineStateManager& pipeline_state_manager_;
	RadeonRaysResources& buffers_;
	bool pipeline_attempted_ = false;
	math::AABB bounds_;
	IPipelineState* histogram_pipeline_ = nullptr;
	IPipelineState* prefix_pipeline_ = nullptr;
	IPipelineState* pack_pipeline_ = nullptr;
};

}  // namespace render
