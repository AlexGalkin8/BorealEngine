#pragma once

#include <engine/render/rendersettings.h>

#include <memory>


namespace render {

class ICommandList;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
enum class EResourceState;
struct PostprocessInputs;


struct ToneMappingParams
{
	float exposure = 1.0f;
	EDebugRenderView debug_view = EDebugRenderView::kFinal;
	ETaaDebugView taa_debug_view = ETaaDebugView::kOff;
	const ITexture* auto_exposure = nullptr;
	bool resolve_only = false;
};


class ToneMappingPass final
{
public:
	static std::unique_ptr<ToneMappingPass> create(IPipelineStateManager& pipeline_state_manager);

	void record(ICommandList& commands, const PostprocessInputs& inputs, const ITexture& color_hdr, ITexture& output,
		const ToneMappingParams& params) const;

private:
	ToneMappingPass(IPipelineState& pipeline_state);

	IPipelineState& pipeline_state_;
};

}  // namespace render
