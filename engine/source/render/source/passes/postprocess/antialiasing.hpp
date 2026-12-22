#pragma once

#include <engine/math/vector.h>

#include <cstdint>
#include <memory>


namespace render {
struct FrameGraph;
struct FrameContext;

class FxaaPass;
class ICommandList;
class FrameTargetResize;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
class ITaaPass;
enum class EResourceState;
struct PostprocessInputs;
enum class ERenderOutput;
enum class ETaaImplementation;
enum class EDebugRenderView : uint32_t;
struct PostprocessSettings;


class AntiAliasing
{
public:
	static std::unique_ptr<AntiAliasing> create(
		IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation);

	math::Vector2 getTaaJitterPixels() const;
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	bool setTaaImplementation(IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation, uint32_t width, uint32_t height);
	void invalidateTaaHistory();
	bool addTemporalPass(FrameGraph& targets, const FrameContext& frame, const ITexture*& output);
	void recordFxaa(ICommandList& commands, ITexture& input, ITexture& output, uint32_t search_steps) const;
	~AntiAliasing();

private:
	AntiAliasing(IRenderDevice& render_device, std::unique_ptr<ITaaPass> taa_pass, std::unique_ptr<FxaaPass> fxaa_pass);

	IRenderDevice& render_device_;
	std::unique_ptr<ITaaPass> taa_pass_;
	std::unique_ptr<FxaaPass> fxaa_pass_;
};

}  // namespace render
