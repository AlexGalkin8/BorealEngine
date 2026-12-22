#pragma once

#include "interface/gpuresourcemanager.h"

#include <cstdint>
#include <memory>


namespace render {

class FrameTargetResize;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
enum class EResourceState;


class FxaaPass
{
public:
	static std::unique_ptr<FxaaPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);
	FxaaPass(const FxaaPass&) = delete;
	FxaaPass& operator=(const FxaaPass&) = delete;

	ITexture& getInput() const { return *input_; }
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void execute(ITexture& output, EResourceState output_state, uint32_t search_steps) const;

private:
	FxaaPass(IRenderDevice& render_device, IPipelineState& pipeline_state);

	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	UniqueTexture input_;
};

}  // namespace render
