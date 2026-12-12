#pragma once

#include "depthoffieldpass.hpp"
#include "exposurepass.hpp"
#include "lensflarepass.hpp"
#include "motionblurpass.hpp"

#include <engine/math/vector.h>
#ifndef BOREAL_DEPLOY
#include <engine/render/renderpassstatus.h>
#include <engine/render/passmapresources.h>
#endif

#include <cstdint>
#include <memory>


namespace render {

class FrameTargetResize;
class IAntiAliasingPass;
class IBloomPass;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
class ITaaPass;
enum class ERenderOutput;
enum class EResourceState;
enum class ETaaImplementation;
enum class ETaaDebugView : uint32_t;
enum class EDebugRenderView : uint32_t;
struct RenderPassSettings;


struct PostprocessInputs
{
	const ITexture& lighting_hdr;
	ITexture& depth;
	const ITexture& albedo;
	const ITexture& world_normal;
	const ITexture& material;
	const ITexture& ambient_occlusion;
	const ITexture& motion_vectors;
	ITexture& shadow_debug_source;
	const ITexture& reflection_hits;
	math::Vector2 jitter_pixels;
	float near_plane;
	float far_plane;
};


class PostprocessPass
{
public:
	static std::unique_ptr<PostprocessPass> create(
		IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation);

	static bool isTaaActive(EDebugRenderView debug_view, const RenderPassSettings& passes);

	math::Vector2 getTaaJitterPixels() const;
#ifndef BOREAL_DEPLOY
	using PassMapTextures = std::array<const ITexture*, kPassMapResourceCount>;

	enum class PreviewMode : uint32_t
	{
		kHdr,
		kDepth,
		kExposure,
		kLdr,
		kEncodedNormal,
	};

	const RenderPassFrameStatus& getFrameStatus() const { return frame_status_; }
	const PassMapTextures& getPassMapTextures() const { return pass_map_textures_; }
	void recordPassMapConnections(PassMapFrameGraph& graph, EPassMapResource hdr_input, EDebugRenderView debug_view) const;
	void previewResource(const ITexture& texture, ITexture& output, ERenderOutput render_output, PreviewMode mode,
		math::Vector2 depth_range, ITexture* depth_write_source);
#endif
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	bool setTaaImplementation(IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation, uint32_t width, uint32_t height);
	void invalidateTaaHistory();
	void invalidateExposureHistory();

	void execute(const PostprocessInputs& inputs, ITexture& output, EDebugRenderView debug_view, const RenderPassSettings& passes,
		ERenderOutput render_output, float delta_seconds);
	~PostprocessPass();

private:
	PostprocessPass(IRenderDevice& render_device, IPipelineState& pipeline_state, std::unique_ptr<ITaaPass> taa_pass,
		std::unique_ptr<ExposurePass> exposure_pass, std::unique_ptr<IAntiAliasingPass> fxaa_pass);

	void toneMap(const PostprocessInputs& inputs, const ITexture& color_hdr, float exposure, ITexture& output,
		EDebugRenderView debug_view, ETaaDebugView taa_debug_view, EResourceState output_state, bool postprocess_output = false,
		const ITexture* auto_exposure = nullptr) const;
#ifndef BOREAL_DEPLOY
	void recordFrameStatus(const RenderPassSettings& passes, EDebugRenderView debug_view, bool use_taa, bool use_auto_exposure,
		bool use_fxaa, bool expose_debug_lighting);
#endif

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	std::unique_ptr<ITaaPass> taa_pass_;
	MotionBlurPass motion_blur_pass_;
	DepthOfFieldPass depth_of_field_pass_;
	std::unique_ptr<IBloomPass> bloom_pass_;
	LensFlarePass lens_flare_pass_;
	std::unique_ptr<ExposurePass> exposure_pass_;
	std::unique_ptr<IAntiAliasingPass> fxaa_pass_;
#ifndef BOREAL_DEPLOY
	RenderPassFrameStatus frame_status_;
	PassMapTextures pass_map_textures_{};
	IPipelineState* preview_2d_ = nullptr;
	IPipelineState* preview_cube_ = nullptr;
#endif
};

}  // namespace render
