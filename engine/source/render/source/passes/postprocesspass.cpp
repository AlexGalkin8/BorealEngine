#include "postprocesspass.hpp"

#include "antialiasingpass.hpp"
#include "bloompass.hpp"
#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"
#include "taapass.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/renderer.h>
#include <engine/render/debug/gpuprofiler.h>

#include <cmath>
#include <utility>


namespace render {

namespace {

struct PostprocessConstants
{
	float exposure;
	EDebugRenderView debug_view;
	ETaaDebugView taa_debug_view;
	uint32_t auto_exposure_enabled;
};

static_assert(sizeof(PostprocessConstants) == 4 * sizeof(uint32_t));

#ifndef BOREAL_DEPLOY
struct PassPreviewConstants
{
	math::Vector2 inverse_output_size;
	math::Vector2 depth_range;
	uint32_t mode;
};

static_assert(sizeof(PassPreviewConstants) == 5 * sizeof(uint32_t));
#endif

}  // namespace


std::unique_ptr<PostprocessPass> PostprocessPass::create(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation)
{
	GraphicsPipelineDesc postprocess_desc = {};
	postprocess_desc.shader_state.shader_name = "postprocess";
	postprocess_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 9 } });
	postprocess_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PostprocessConstants) / sizeof(uint32_t));
	postprocess_desc.output_merger_state.addRenderTarget(kBackBufferFormat);
	postprocess_desc.output_merger_state.depth_stencil.depth_enable = false;
	postprocess_desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(postprocess_desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to create the postprocess pipeline");

	std::unique_ptr<ITaaPass> taa_pass = ITaaPass::create(render_device, pipeline_state_manager, implementation);
	ASSERT_MSG_RETURN_NULL(taa_pass, "Failed to create the initial TAA pass");
	std::unique_ptr<ExposurePass> exposure_pass = ExposurePass::create(render_device, pipeline_state_manager);
	ASSERT_MSG_RETURN_NULL(exposure_pass, "Failed to initialize exposure metering");
	std::unique_ptr<IAntiAliasingPass> fxaa_pass = IAntiAliasingPass::create<EAntiAliasingMethod::kFxaa>(render_device, pipeline_state_manager);
	if (!fxaa_pass)
	{
		return nullptr;
	}
	auto pass = std::unique_ptr<PostprocessPass>(
		new PostprocessPass(render_device, *pipeline_state, std::move(taa_pass), std::move(exposure_pass), std::move(fxaa_pass)));
#ifndef BOREAL_DEPLOY
	GraphicsPipelineDesc preview_desc = postprocess_desc;
	preview_desc.shader_state.shader_name = "pass_resource_preview";
	preview_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	preview_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PassPreviewConstants) / sizeof(uint32_t));
	pass->preview_2d_ = pipeline_state_manager.createPipelineState(preview_desc);
	preview_desc.shader_state.addDefine(L"CUBE_PREVIEW", L"1");
	pass->preview_cube_ = pipeline_state_manager.createPipelineState(preview_desc);
	if (!pass->preview_2d_ || !pass->preview_cube_)
	{
		return nullptr;
	}
#endif
	return pass;
}


bool PostprocessPass::isTaaActive(EDebugRenderView debug_view, const RenderPassSettings& passes)
{
	return passes.taa && !passes.fxaa && passes.gbuffer && passes.postprocess && debug_view == EDebugRenderView::kFinal;
}


math::Vector2 PostprocessPass::getTaaJitterPixels() const
{
	return taa_pass_->getJitterPixels();
}


void PostprocessPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	taa_pass_->resize(width, height, targets);
	fxaa_pass_->resize(width, height, targets);
}


bool PostprocessPass::setTaaImplementation(
	IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation, uint32_t width, uint32_t height)
{
	std::unique_ptr<ITaaPass> replacement = ITaaPass::create(render_device_, pipeline_state_manager, implementation);
	ASSERT_MSG_RETURN(replacement, false, "Failed to create the requested TAA pass");

	FrameTargetResize targets(render_device_.getResourceManager());
	replacement->resize(width, height, targets);
	ASSERT_MSG_RETURN(targets.apply(), false, "Failed to allocate the requested TAA history");

	render_device_.waitGpuIdle();
	taa_pass_->releaseTargets();
	taa_pass_ = std::move(replacement);
	return true;
}


void PostprocessPass::invalidateTaaHistory()
{
	taa_pass_->invalidateHistory();
}


void PostprocessPass::invalidateExposureHistory()
{
	exposure_pass_->invalidateHistory();
}


void PostprocessPass::execute(const PostprocessInputs& inputs, ITexture& output, EDebugRenderView debug_view, const RenderPassSettings& passes,
	ERenderOutput render_output, float delta_seconds)
{
	PROFILE_CPU("Postprocess");
	const EResourceState output_state = render_output == ERenderOutput::kBackBuffer ? EResourceState::kPresent : EResourceState::kShaderResource;
	const bool use_auto_exposure = passes.postprocess && passes.exposure && passes.auto_exposure && passes.tone_mapping;
	if (!use_auto_exposure)
	{
		invalidateExposureHistory();
	}
	const bool use_taa = isTaaActive(debug_view, passes);
	if (!use_taa)
	{
		invalidateTaaHistory();
	}
	const bool expose_debug_lighting = debug_view == EDebugRenderView::kScreenSpaceReflectionColor ||
		debug_view == EDebugRenderView::kDirectOnly || debug_view == EDebugRenderView::kDiffuseIblOnly ||
		debug_view == EDebugRenderView::kIndirectOnly || debug_view == EDebugRenderView::kSoftwareGiSkyBounce ||
		debug_view == EDebugRenderView::kSsgiRaw ||
		debug_view == EDebugRenderView::kRsmGather || debug_view == EDebugRenderView::kRsmIndirect;
	const bool use_fxaa = passes.fxaa && passes.tone_mapping;
#ifndef BOREAL_DEPLOY
	recordFrameStatus(passes, debug_view, use_taa, use_auto_exposure, use_fxaa, expose_debug_lighting);
	pass_map_textures_.fill(nullptr);
	const auto record_texture = [this](EPassMapResource resource, const ITexture* texture)
	{
		pass_map_textures_[static_cast<size_t>(resource)] = texture;
	};
	record_texture(EPassMapResource::kPostprocessInput, &inputs.lighting_hdr);
#endif
	if (debug_view != EDebugRenderView::kFinal)
	{
		const float exposure = expose_debug_lighting && passes.exposure
			? std::exp2(passes.exposure_ev) : 1.0f;
		toneMap(inputs, inputs.lighting_hdr, exposure, output, debug_view, ETaaDebugView::kOff, output_state);
		return;
	}
	if (!passes.postprocess)
	{
		toneMap(inputs, inputs.lighting_hdr, 1.0f, output, EDebugRenderView::kLightingHDR, ETaaDebugView::kOff, output_state);
		return;
	}

	const ITexture& temporal_color_hdr = use_taa
		? taa_pass_->execute({ inputs.lighting_hdr, inputs.depth, inputs.motion_vectors, inputs.jitter_pixels, inputs.near_plane, inputs.far_plane })
		: inputs.lighting_hdr;
#ifndef BOREAL_DEPLOY
	record_texture(EPassMapResource::kTemporalColor, use_taa ? &temporal_color_hdr : nullptr);
#endif
	if (use_taa && passes.taa_debug_view != ETaaDebugView::kOff)
	{
		toneMap(inputs, temporal_color_hdr, 1.0f, output, debug_view, passes.taa_debug_view, output_state, true);
		return;
	}

	const float exposure = passes.exposure ? std::exp2(passes.exposure_ev) : 1.0f;
	const ITexture* auto_exposure = use_auto_exposure
		? &exposure_pass_->execute(temporal_color_hdr, delta_seconds, passes.exposure_brighten_rate, passes.exposure_darken_rate) : nullptr;
	const ITexture& motion_blurred_hdr = passes.motion_blur ? motion_blur_pass_.execute(temporal_color_hdr, inputs.depth) : temporal_color_hdr;
	const ITexture& focused_color_hdr = passes.depth_of_field ? depth_of_field_pass_.execute(motion_blurred_hdr, inputs.depth) : motion_blurred_hdr;
	const ITexture& bloom_composited_hdr = passes.bloom ? bloom_pass_->execute(focused_color_hdr) : focused_color_hdr;
	const ITexture& flare_composited_hdr = passes.lens_flare
		? lens_flare_pass_.execute(focused_color_hdr, bloom_composited_hdr) : bloom_composited_hdr;
	ITexture& tone_mapped_output = use_fxaa ? fxaa_pass_->getInput() : output;
#ifndef BOREAL_DEPLOY
	record_texture(EPassMapResource::kAutoExposure, auto_exposure);
	record_texture(EPassMapResource::kMotionBlurColor, &motion_blurred_hdr);
	record_texture(EPassMapResource::kFocusedColor, &focused_color_hdr);
	record_texture(EPassMapResource::kBloomColor, &bloom_composited_hdr);
	record_texture(EPassMapResource::kLensFlareColor, &flare_composited_hdr);
	record_texture(EPassMapResource::kToneMappedColor, passes.tone_mapping ? &tone_mapped_output : nullptr);
#endif
	toneMap(inputs, flare_composited_hdr, exposure, tone_mapped_output,
		passes.tone_mapping ? debug_view : EDebugRenderView::kLightingHDR, ETaaDebugView::kOff,
		use_fxaa ? EResourceState::kShaderResource : output_state, true, auto_exposure);
	if (use_fxaa)
	{
		fxaa_pass_->execute(output, output_state);
	}
}


PostprocessPass::~PostprocessPass() = default;


PostprocessPass::PostprocessPass(IRenderDevice& render_device, IPipelineState& pipeline_state, std::unique_ptr<ITaaPass> taa_pass,
	std::unique_ptr<ExposurePass> exposure_pass, std::unique_ptr<IAntiAliasingPass> fxaa_pass)
	: render_device_(render_device)
	, pipeline_state_(pipeline_state)
	, taa_pass_(std::move(taa_pass))
	, bloom_pass_(IBloomPass::create<EBloomImplementation::kRaster>())
	, exposure_pass_(std::move(exposure_pass))
	, fxaa_pass_(std::move(fxaa_pass))
{}


void PostprocessPass::toneMap(
	const PostprocessInputs& inputs, const ITexture& color_hdr, float exposure, ITexture& output,
	EDebugRenderView debug_view, ETaaDebugView taa_debug_view, EResourceState output_state, bool postprocess_output,
	const ITexture* auto_exposure) const
{
	const PostprocessConstants constants = { exposure, debug_view, taa_debug_view, auto_exposure != nullptr };
	const bool show_shadow_map = debug_view == EDebugRenderView::kShadowMap && isDepthTextureFormat(inputs.shadow_debug_source.getDesc().format);
	const char* command_name = postprocess_output ? "Postprocess" : "Resolve output";
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, command_name);
	if (show_shadow_map)
	{
		commands.transitionTexture(inputs.shadow_debug_source, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	}
	commands.transitionTexture(output, output_state, EResourceState::kRenderTarget);
	commands.setRenderTarget(output);
	commands.setPipelineState(pipeline_state_);
	commands.setFullscreenViewport(output);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&color_hdr),
		DescriptorResource::textureSRV(&inputs.albedo), DescriptorResource::textureSRV(&inputs.world_normal),
		DescriptorResource::textureSRV(&inputs.material), DescriptorResource::textureSRV(&inputs.ambient_occlusion),
		DescriptorResource::textureSRV(&inputs.shadow_debug_source), DescriptorResource::textureSRV(&inputs.motion_vectors),
		DescriptorResource::textureSRV(auto_exposure ? auto_exposure : &color_hdr),
		DescriptorResource::textureSRV(&inputs.reflection_hits) });
	commands.setGraphicsRoot32BitConstants(1, sizeof(PostprocessConstants) / sizeof(uint32_t), &constants);
	if (debug_view == EDebugRenderView::kFinal && taa_debug_view == ETaaDebugView::kOff)
	{
		PROFILE_GPU(commands, "Tone mapping");
		commands.draw(3, 0);
	}
	else
	{
		commands.draw(3, 0);
	}
	commands.transitionTexture(output, EResourceState::kRenderTarget, output_state);
	if (show_shadow_map)
	{
		commands.transitionTexture(inputs.shadow_debug_source, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	}
	render_device_.submitCommandList(commands);
}


#ifndef BOREAL_DEPLOY
void PostprocessPass::recordPassMapConnections(PassMapFrameGraph& graph, EPassMapResource hdr_input, EDebugRenderView debug_view) const
{
	using Pass = ERenderPass;
	using Resource = EPassMapResource;
	using View = EDebugRenderView;
	const auto scheduled = [this](Pass pass) { return frame_status_.get(pass) == ERenderPassStatus::kScheduled; };
	if (debug_view != View::kFinal)
	{
		switch (debug_view)
		{
		case View::kAlbedo: hdr_input = Resource::kGBufferAlbedo; break;
		case View::kWorldNormal: hdr_input = Resource::kGBufferNormal; break;
		case View::kRoughness:
		case View::kMetallic: hdr_input = Resource::kGBufferMaterial; break;
		case View::kAmbientOcclusion: hdr_input = Resource::kSsao; break;
		case View::kShadowVisibility: hdr_input = Resource::kShadowVisibility; break;
		case View::kMotionVectors: hdr_input = Resource::kGBufferMotion; break;
		case View::kScreenSpaceReflectionHits: hdr_input = Resource::kReflectionHits; break;
		default: break;
		}
		graph.read(Pass::kPostprocess, { hdr_input });
		return;
	}

	if (scheduled(Pass::kTaa))
	{
		graph.read(Pass::kTaa, { hdr_input, Resource::kDepth, Resource::kGBufferMotion });
		graph.write(Pass::kTaa, { Resource::kTemporalColor });
		hdr_input = Resource::kTemporalColor;
	}
	if (scheduled(Pass::kExposure))
	{
		graph.read(Pass::kExposure, { hdr_input });
		graph.write(Pass::kExposure, { Resource::kAutoExposure });
	}
	if (scheduled(Pass::kToneMapping))
	{
		graph.read(Pass::kToneMapping, { hdr_input });
		if (scheduled(Pass::kExposure))
		{
			graph.read(Pass::kToneMapping, { Resource::kAutoExposure });
		}
		graph.write(Pass::kToneMapping, { Resource::kToneMappedColor });
		if (scheduled(Pass::kFxaa))
		{
			graph.read(Pass::kFxaa, { Resource::kToneMappedColor });
		}
	}
	else if (!scheduled(Pass::kTaa))
	{
		graph.read(Pass::kPostprocess, { hdr_input });
	}
}


void PostprocessPass::previewResource(const ITexture& texture, ITexture& output, ERenderOutput render_output, PreviewMode mode,
	math::Vector2 depth_range, ITexture* depth_write_source)
{
	if (&texture == &output)
	{
		return;
	}

	const EResourceState output_state = render_output == ERenderOutput::kBackBuffer ? EResourceState::kPresent : EResourceState::kShaderResource;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Pass resource preview");
	if (depth_write_source)
	{
		commands.transitionTexture(*depth_write_source, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	}
	commands.transitionTexture(output, output_state, EResourceState::kRenderTarget);
	commands.setRenderTarget(output);
	commands.setFullscreenViewport(output);
	commands.setPipelineState(texture.getDesc().cube ? *preview_cube_ : *preview_2d_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&texture) });
	const PassPreviewConstants constants = {
		{ 1.0f / static_cast<float>(output.getWidth()), 1.0f / static_cast<float>(output.getHeight()) },
		depth_range, static_cast<uint32_t>(mode)
	};
	commands.setGraphicsRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
	commands.transitionTexture(output, EResourceState::kRenderTarget, output_state);
	if (depth_write_source)
	{
		commands.transitionTexture(*depth_write_source, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	}
	render_device_.submitCommandList(commands);
}


void PostprocessPass::recordFrameStatus(const RenderPassSettings& passes, EDebugRenderView debug_view, bool use_taa, bool use_auto_exposure,
	bool use_fxaa, bool expose_debug_lighting)
{
	using Pass = ERenderPass;
	using State = ERenderPassStatus;
	const bool debug_output = debug_view != EDebugRenderView::kFinal;
	const bool taa_output = use_taa && passes.taa_debug_view != ETaaDebugView::kOff;
	State blocker = State::kScheduled;
	if (!passes.postprocess)
	{
		blocker = State::kNeedsPostprocess;
	}
	else if (debug_output)
	{
		blocker = State::kDebugView;
	}
	else if (taa_output)
	{
		blocker = State::kTaaDebugView;
	}

	frame_status_.set(Pass::kPostprocess, passes.postprocess, debug_output ? State::kDebugView : State::kScheduled);
	State taa_status = blocker;
	if (use_taa)
	{
		taa_status = State::kScheduled;
	}
	else if (blocker == State::kScheduled)
	{
		taa_status = passes.fxaa ? State::kUsingFxaa : State::kNeedsGBuffer;
	}
	frame_status_.set(Pass::kTaa, passes.taa, taa_status);

	State exposure_status = blocker;
	if (expose_debug_lighting || (blocker == State::kScheduled && passes.tone_mapping))
	{
		exposure_status = !debug_output && use_auto_exposure ? State::kScheduled : State::kManualExposure;
	}
	else if (blocker == State::kScheduled)
	{
		exposure_status = State::kNeedsToneMapping;
	}
	frame_status_.set(Pass::kExposure, passes.exposure, exposure_status);

	const State stub_status = blocker == State::kScheduled ? State::kUnimplemented : blocker;
	frame_status_.set(Pass::kMotionBlur, passes.motion_blur, stub_status);
	frame_status_.set(Pass::kDepthOfField, passes.depth_of_field, stub_status);
	frame_status_.set(Pass::kBloom, passes.bloom, stub_status);
	frame_status_.set(Pass::kLensFlare, passes.lens_flare, stub_status);
	frame_status_.set(Pass::kToneMapping, passes.tone_mapping, blocker);
	const State fxaa_status = blocker == State::kScheduled && !use_fxaa ? State::kNeedsToneMapping : blocker;
	frame_status_.set(Pass::kFxaa, passes.fxaa, fxaa_status);
}
#endif


}  // namespace render
