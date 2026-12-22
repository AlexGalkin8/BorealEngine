#pragma once

#include "antialiasing.hpp"
#include "postprocessinputs.hpp"

#include <cstdint>
#include <memory>


namespace render {

class FrameTargetResize;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
class ToneMappingPass;
enum class ERenderOutput;
struct FrameContext;
struct LightingResult;


class PostprocessPass
{
public:
	static std::unique_ptr<PostprocessPass> create(
		IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation);

	AntiAliasing& antiAliasing() { return *anti_aliasing_; }
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void invalidateExposureHistory();

	PostprocessResult execute(const FrameContext& frame, const LightingResult& lighting, ITexture& output,
		ERenderOutput render_output, float delta_seconds);
	~PostprocessPass();

private:
	PostprocessPass(std::unique_ptr<ToneMappingPass> tone_mapping, std::unique_ptr<AntiAliasing> anti_aliasing,
		std::unique_ptr<Exposure> exposure);

	std::unique_ptr<ToneMappingPass> tone_mapping_;
	std::unique_ptr<AntiAliasing> anti_aliasing_;
	std::unique_ptr<Exposure> exposure_;
};

}  // namespace render
