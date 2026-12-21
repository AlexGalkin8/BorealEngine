#include "ambientocclusionpass.hpp"

#include "ambientocclusionconstants.hpp"
#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/scene/camera.h>

#include <algorithm>


namespace render {

namespace {

class RasterAmbientOcclusionPass final : public IAmbientOcclusionPass
{
public:
	RasterAmbientOcclusionPass(IRenderDevice& render_device, IPipelineState& pipeline_state, IPipelineState& blur_pipeline_state)
		: render_device_(render_device)
		, pipeline_state_(pipeline_state)
		, blur_pipeline_state_(blur_pipeline_state)
	{}

	~RasterAmbientOcclusionPass() override
	{
		GpuResourceManager& resources = render_device_.getResourceManager();
		if (raw_output_)
		{
			resources.releaseTexture(*raw_output_);
		}
		if (output_)
		{
			resources.releaseTexture(*output_);
		}
	}

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) override
	{
		ITexture::Desc desc = {};
		desc.width = width;
		desc.height = height;
		desc.format = kAmbientOcclusionFormat;
		desc.render_target = true;
		targets.allocate(raw_output_, desc, "AmbientOcclusionRaw");
		targets.allocate(output_, desc, "AmbientOcclusion");
	}

	const ITexture& execute(const scene::Camera& camera, const AmbientOcclusionInputs& inputs, const RenderPassSettings& passes) override
	{
		ITexture& depth = inputs.depth;
		const ITexture& world_normal = inputs.world_normal;
		PROFILE_CPU("Raster SSAO");
		const AmbientOcclusionConstants constants = {
			camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(),
			passes.ambient_occlusion.ssao_radius, passes.ambient_occlusion.ssao_power, passes.ambient_occlusion.ssao_noise_pattern,
			std::clamp(passes.ambient_occlusion.ssao_sample_count, kMinSsaoSampleCount, kMaxSsaoSampleCount)
		};
		ITexture& target = *raw_output_;
		ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Raster SSAO");
		commands.transitionTexture(depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		commands.transitionTexture(target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		commands.setRenderTarget(target);
		commands.setPipelineState(pipeline_state_);
		commands.setFullscreenViewport(target);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&world_normal) });
		commands.setGraphicsRoot32BitConstants(1, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t), &constants);
		commands.draw(3, 0);
		commands.transitionTexture(target, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		if (!passes.ambient_occlusion.blur)
		{
			commands.transitionTexture(depth, EResourceState::kShaderResource, EResourceState::kDepthWrite);
			render_device_.submitCommandList(commands);
			return target;
		}

		ITexture& output = *output_;
		commands.transitionTexture(output, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		commands.setRenderTarget(output);
		commands.setPipelineState(blur_pipeline_state_);
		commands.setFullscreenViewport(output);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&target), DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&world_normal)
		});
		commands.setGraphicsRoot32BitConstants(1, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t), &constants);
		commands.draw(3, 0);
		commands.transitionTexture(output, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		commands.transitionTexture(depth, EResourceState::kShaderResource, EResourceState::kDepthWrite);
		render_device_.submitCommandList(commands);
		return output;
	}

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	IPipelineState& blur_pipeline_state_;
	ITexture* raw_output_ = nullptr;
	ITexture* output_ = nullptr;
};

}  // namespace


template<>
std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create<EAmbientOcclusion::kRaster>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc ao_desc = {};
	ao_desc.shader_state.shader_name = "ssao_raster";
	ao_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 2 } });
	ao_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t));
	ao_desc.output_merger_state.addRenderTarget(kAmbientOcclusionFormat);
	ao_desc.output_merger_state.depth_stencil.depth_enable = false;
	ao_desc.output_merger_state.depth_stencil.depth_write = false;
	GraphicsPipelineDesc blur_desc = ao_desc;
	blur_desc.shader_state.shader_name = "ssao_blur";
	blur_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 3 } });
	IPipelineState* ao_pipeline_state = pipeline_state_manager.createPipelineState(ao_desc);
	ASSERT_MSG_RETURN_NULL(ao_pipeline_state, "Failed to create the raster SSAO pipeline");
	IPipelineState* blur_pipeline_state = pipeline_state_manager.createPipelineState(blur_desc);
	ASSERT_MSG_RETURN_NULL(blur_pipeline_state, "Failed to create the raster SSAO blur pipeline");
	return std::make_unique<RasterAmbientOcclusionPass>(render_device, *ao_pipeline_state, *blur_pipeline_state);
}

}  // namespace render
