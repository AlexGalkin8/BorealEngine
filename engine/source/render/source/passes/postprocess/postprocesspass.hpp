#pragma once

#include "antialiasing.hpp"
#include "postprocessinputs.hpp"

#include <cstdint>
#include <memory>
#include <optional>


namespace render {

class FrameTargetResize;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
class ToneMappingPass;
struct FrameGraph;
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

	bool addPasses(FrameGraph& targets, const FrameContext& frame, const std::optional<LightingResult>& lighting,
		PostprocessResult& result, ERenderOutput render_output, float delta_seconds, bool fxaa);
	~PostprocessPass();

private:
	PostprocessPass(std::unique_ptr<ToneMappingPass> tone_mapping, std::unique_ptr<AntiAliasing> anti_aliasing,
		std::unique_ptr<Exposure> exposure);

private:
	std::unique_ptr<ToneMappingPass> tone_mapping_;
	std::unique_ptr<AntiAliasing> anti_aliasing_;
	std::unique_ptr<Exposure> exposure_;
};

}  // namespace render
