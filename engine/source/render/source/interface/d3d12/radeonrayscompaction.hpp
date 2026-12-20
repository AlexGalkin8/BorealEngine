#pragma once

#include <cstddef>
#include <cstdint>


namespace render {

class D3D12CommandList;
class IBuffer;
class IPipelineState;
class IPipelineStateManager;
class RadeonRaysResources;


class RadeonRaysCompaction final
{
public:
	RadeonRaysCompaction(IPipelineStateManager& pipeline_state_manager, RadeonRaysResources& buffers);

	bool prepare(uint32_t count);
	void compactRays(D3D12CommandList& commands, IBuffer& rays, uint32_t count, size_t ray_offset);
	void scatterHits(D3D12CommandList& commands, IBuffer& hits, uint32_t count, size_t hit_offset, bool closest_hit, bool traced);

private:
	IPipelineStateManager& pipeline_state_manager_;
	RadeonRaysResources& buffers_;
	bool pipeline_attempted_ = false;
	IPipelineState* compaction_pipeline_ = nullptr;
	IPipelineState* scatter_pipeline_ = nullptr;
};

}  // namespace render
