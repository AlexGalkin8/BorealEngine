#include "ambientocclusionpass.hpp"

#include "ambientocclusionconstants.hpp"
#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/profiler.h>
#include <engine/scene/camera.h>

#include <algorithm>


namespace render {

namespace {

class ComputeAmbientOcclusionPass final : public IAmbientOcclusionPass
{
public:
	ComputeAmbientOcclusionPass(IRenderDevice& render_device, IPipelineState& pipeline_state, IPipelineState& blur_pipeline_state)
		: render_device_(render_device)
		, pipeline_state_(pipeline_state)
		, blur_pipeline_state_(blur_pipeline_state)
	{}

	~ComputeAmbientOcclusionPass() override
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
		desc.unordered_access = true;
		targets.allocate(raw_output_, desc, "ComputeAmbientOcclusionRaw");
		targets.allocate(output_, desc, "ComputeAmbientOcclusion");
	}

	const ITexture& execute(const scene::Camera& camera, const AmbientOcclusionInputs& inputs, const RenderPassSettings& passes) override
	{
		ITexture& depth = inputs.depth;
		const ITexture& world_normal = inputs.world_normal;
		PROFILE_CPU("Compute SSAO");
		const AmbientOcclusionConstants constants = {
			camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(),
			passes.ambient_occlusion.ssao_radius, passes.ambient_occlusion.ssao_power, passes.ambient_occlusion.ssao_noise_pattern,
			std::clamp(passes.ambient_occlusion.ssao_sample_count, kMinSsaoSampleCount, kMaxSsaoSampleCount)
		};
		ITexture& raw_output = *raw_output_;
		ITexture& output = *output_;
		// Match the thread group size in both SSAO compute shaders.
		constexpr uint32_t kGroupSize = 8;
		const uint32_t groups_x = (output.getWidth() + kGroupSize - 1) / kGroupSize;
		const uint32_t groups_y = (output.getHeight() + kGroupSize - 1) / kGroupSize;

		ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Compute SSAO");
		commands.transitionTexture(depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		commands.transitionTexture(raw_output, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
		commands.setPipelineState(pipeline_state_);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&world_normal), DescriptorResource::textureUAV(raw_output)
		});
		commands.setComputeRoot32BitConstants(1, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t), &constants);
		commands.dispatch(groups_x, groups_y, 1);
		commands.transitionTexture(raw_output, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);

		if (!passes.ambient_occlusion.blur)
		{
			commands.transitionTexture(depth, EResourceState::kShaderResource, EResourceState::kDepthWrite);
			render_device_.submitCommandList(commands);
			return raw_output;
		}

		commands.transitionTexture(output, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
		commands.setPipelineState(blur_pipeline_state_);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&raw_output), DescriptorResource::textureSRV(&depth),
			DescriptorResource::textureSRV(&world_normal), DescriptorResource::textureUAV(output)
		});
		commands.setComputeRoot32BitConstants(1, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t), &constants);
		commands.dispatch(groups_x, groups_y, 1);
		commands.transitionTexture(output, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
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
std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create<EAmbientOcclusion::kCompute>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	ComputePipelineDesc desc = {};
	desc.shader_state.shader_name = "ssao_compute";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 2 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t));
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to initialize compute SSAO pipeline");
	ComputePipelineDesc blur_desc = desc;
	blur_desc.shader_state.shader_name = "ssao_blur_compute";
	blur_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	IPipelineState* blur_pipeline_state = pipeline_state_manager.createPipelineState(blur_desc);
	ASSERT_MSG_RETURN_NULL(blur_pipeline_state, "Failed to initialize compute SSAO blur pipeline");
	return std::make_unique<ComputeAmbientOcclusionPass>(render_device, *pipeline_state, *blur_pipeline_state);
}

}  // namespace render
