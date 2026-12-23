#include "rendergraph/rendergraph.hpp"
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
	ComputeAmbientOcclusionPass(IRenderDevice&, IPipelineState& pipeline_state, IPipelineState& blur_pipeline_state)
		: pipeline_state_(pipeline_state)
		, blur_pipeline_state_(blur_pipeline_state)
	{}

	bool addPasses(const scene::Camera& camera, AmbientOcclusionInputs inputs, const RenderPassSettings& passes, GraphTextureHandle& output) override
	{
		auto& graph = inputs.targets.graph;
		const auto& size = graph.getTexture(inputs.targets.depth)->desc;
		const auto normal = inputs.targets.colors[1];
		PROFILE_CPU("Compute SSAO");
		const AmbientOcclusionConstants constants = {
			camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(),
			passes.ambient_occlusion.ssao_radius, passes.ambient_occlusion.ssao_power, passes.ambient_occlusion.ssao_noise_pattern,
			std::clamp(passes.ambient_occlusion.ssao_sample_count, kMinSsaoSampleCount, kMaxSsaoSampleCount)
		};
		const auto source = inputs.targets.depth;
		ITexture::Desc desc{ size.width, size.height, 1, 1, kAmbientOcclusionFormat };
		desc.unordered_access = true;
		const auto raw = graph.createTexture("Compute SSAO raw", desc, EGpuMemoryGroup::kAO);
		const bool filter = passes.ambient_occlusion.blur;
		const auto result = filter ? graph.createTexture("Compute SSAO filtered", desc, EGpuMemoryGroup::kAO) : raw;
		const uint32_t groups_x = (desc.width + 7) / 8;
		const uint32_t groups_y = (desc.height + 7) / 8;
		if (!graph.addPass("Compute SSAO", [&](RenderGraphBuilder& builder)
		{
			inputs.declare(builder);
			builder.read(normal);
			builder.read(source, EResourceState::kShaderResource);
			builder.singleDispatch();
			builder.write(raw, EResourceState::kUnorderedAccess);
		}, [=, this](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			auto& target = context.getTexture(raw);
			commands.setPipelineState(pipeline_state_);
			commands.setDescriptorSet(0, {
				DescriptorResource::textureSRV(&context.getTexture(source)), DescriptorResource::textureSRV(&context.getTexture(normal)), DescriptorResource::textureUAV(target)
			});
			commands.setComputeRoot32BitConstants(1, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t), &constants);
			commands.dispatch(groups_x, groups_y, 1);
		})) return false;
		if (filter && !graph.addPass("Compute SSAO blur", [&](RenderGraphBuilder& builder)
		{
			inputs.declare(builder);
			builder.read(normal);
			builder.read(source);
			builder.read(raw, EResourceState::kShaderResource);
			builder.singleDispatch();
			builder.write(result, EResourceState::kUnorderedAccess);
		}, [=, this](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			auto& target = context.getTexture(raw);
			auto& output = context.getTexture(result);
			commands.setPipelineState(blur_pipeline_state_);
			commands.setDescriptorSet(0, {
				DescriptorResource::textureSRV(&target), DescriptorResource::textureSRV(&context.getTexture(source)),
				DescriptorResource::textureSRV(&context.getTexture(normal)), DescriptorResource::textureUAV(output)
			});
			commands.setComputeRoot32BitConstants(1, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t), &constants);
			commands.dispatch(groups_x, groups_y, 1);
		})) return false;
		output = result;
		return true;
	}

private:
	IPipelineState& pipeline_state_;
	IPipelineState& blur_pipeline_state_;
};

}  // namespace


template<>
std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create<EAmbientOcclusion::kCompute>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	ComputePipelineDesc desc = {};
	desc.shader_state.shader_name = "lighting/ambientocclusion/ssao_compute";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 2 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t));
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to initialize compute SSAO pipeline");
	ComputePipelineDesc blur_desc = desc;
	blur_desc.shader_state.shader_name = "lighting/ambientocclusion/ssao_blur_compute";
	blur_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	IPipelineState* blur_pipeline_state = pipeline_state_manager.createPipelineState(blur_desc);
	ASSERT_MSG_RETURN_NULL(blur_pipeline_state, "Failed to initialize compute SSAO blur pipeline");
	return std::make_unique<ComputeAmbientOcclusionPass>(render_device, *pipeline_state, *blur_pipeline_state);
}

}  // namespace render
