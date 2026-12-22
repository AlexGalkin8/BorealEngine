#pragma once

#include "interface/commandlist.h"

#include <cstdint>
#include <memory>


namespace render {

class ITexture;
class IPipelineState;
class IPipelineStateManager;


class FxaaPass
{
public:
	static std::unique_ptr<FxaaPass> create(IPipelineStateManager& pipeline_state_manager);
	FxaaPass(const FxaaPass&) = delete;
	FxaaPass& operator=(const FxaaPass&) = delete;

	void record(ICommandList& commands, ITexture& input, ITexture& output, uint32_t search_steps) const;

private:
	explicit FxaaPass(IPipelineState& pipeline_state);

private:
	IPipelineState& pipeline_state_;
};

}  // namespace render
