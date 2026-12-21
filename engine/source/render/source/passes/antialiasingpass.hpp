#pragma once

#include <cstdint>
#include <memory>


namespace render {

class FrameTargetResize;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
enum class EResourceState;


enum class EAntiAliasingMethod
{
	kFxaa,
};


class IAntiAliasingPass
{
public:
	template<EAntiAliasingMethod method>
	static std::unique_ptr<IAntiAliasingPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager) = delete;

	virtual ~IAntiAliasingPass() = default;

	virtual ITexture& getInput() const = 0;
	virtual void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) = 0;
	virtual void execute(ITexture& output, EResourceState output_state, uint32_t search_steps) const = 0;
};


template<>
std::unique_ptr<IAntiAliasingPass> IAntiAliasingPass::create<EAntiAliasingMethod::kFxaa>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

}  // namespace render
