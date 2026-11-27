#pragma once

#include "depthoffieldpass.hpp"
#include "exposurepass.hpp"
#include "lensflarepass.hpp"
#include "motionblurpass.hpp"

#include <cstdint>
#include <memory>


namespace render {

class IAntiAliasingPass;
class IBloomPass;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
enum class EDebugRenderView : uint32_t;
struct RenderPassSettings;


struct PostprocessInputs
{
	const ITexture& lighting_hdr;
	const ITexture& depth;
	const ITexture& albedo;
	const ITexture& world_normal;
	const ITexture& material;
	const ITexture& ambient_occlusion;
	const ITexture& motion_vectors;
	ITexture& shadow_debug_source;
};


class PostprocessPass
{
public:
	static std::unique_ptr<PostprocessPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	void execute(const PostprocessInputs& inputs, ITexture& output, EDebugRenderView debug_view, const RenderPassSettings& passes);
	~PostprocessPass();

private:
	PostprocessPass(IRenderDevice& render_device, IPipelineState& pipeline_state);

	void toneMap(const PostprocessInputs& inputs, const ITexture& color_hdr, float exposure, ITexture& output, EDebugRenderView debug_view) const;

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	std::unique_ptr<IAntiAliasingPass> taa_pass_;
	MotionBlurPass motion_blur_pass_;
	DepthOfFieldPass depth_of_field_pass_;
	std::unique_ptr<IBloomPass> bloom_pass_;
	LensFlarePass lens_flare_pass_;
	ExposurePass exposure_pass_;
	std::unique_ptr<IAntiAliasingPass> fxaa_pass_;
};

}  // namespace render
