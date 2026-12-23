#pragma once

#include "interface/gpuresourcemanager.h"

#include <engine/core/utility/utility.h>

#ifndef BOREAL_DEPLOY
#include "renderer.h"
#endif

#include <array>
#include <cstdint>
#include <memory>


namespace scene {
class Camera;
}

namespace render {

class ICommandList;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;


struct PointLightCullingOutput
{
	const IBuffer* masks = nullptr;
	uint32_t columns = 0;
};


class PointLightCullingPass final : public utility::NonCopyable
{
public:
	static std::unique_ptr<PointLightCullingPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	// The caller recycles the slot only after its lighting submission fence completes.
	static IBuffer::Desc maskDesc(uint32_t light_count, uint32_t width, uint32_t height);
	PointLightCullingOutput record(ICommandList& commands, IBuffer& masks, const scene::Camera& camera, const IBuffer& lights, const IBuffer& sorted_indices,
		uint32_t light_count, uint32_t width, uint32_t height, uint32_t slot);
#ifndef BOREAL_DEPLOY
	std::optional<PointLightCullingStats> getStats() const { return stats_; }
	void recordStatsSubmission(uint32_t slot, FenceValue fence);
	void resetStats();
#endif

private:
#ifndef BOREAL_DEPLOY
	struct Readback
	{
		UniqueBuffer buffer;
		FenceValue fence = 0;
		uint32_t checked_lights = 0;
	};
#endif

	PointLightCullingPass(IRenderDevice& render_device, IPipelineState& pipeline_state);
#ifndef BOREAL_DEPLOY
	void collectStats();
#endif

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
#ifndef BOREAL_DEPLOY
	std::array<Readback, kBackBufferCount> readbacks_;
	std::optional<PointLightCullingStats> stats_;
#endif
};

}  // namespace render
