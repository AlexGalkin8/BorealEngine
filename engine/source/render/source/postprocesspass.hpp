#pragma once

#include <cstdint>
#include <memory>


namespace render {

class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
enum class EDebugRenderView : uint32_t;


struct PostprocessInputs
{
	const ITexture& lighting_hdr;
	const ITexture& albedo;
	const ITexture& world_normal;
	const ITexture& material;
	const ITexture& ambient_occlusion;
	ITexture& shadow_debug_source;
};


class PostprocessPass
{
public:
	static std::unique_ptr<PostprocessPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	void execute(const PostprocessInputs& inputs, ITexture& output, EDebugRenderView debug_view) const;

private:
	PostprocessPass(IRenderDevice& render_device, IPipelineState& pipeline_state);

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
};

}  // namespace render
