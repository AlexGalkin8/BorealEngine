#include "rendergraph/rendergraph.hpp"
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
	RasterAmbientOcclusionPass(IRenderDevice&, IPipelineState& pipeline_state, IPipelineState& blur_pipeline_state)
		: pipeline_state_(pipeline_state)
		, blur_pipeline_state_(blur_pipeline_state)
	{}

	bool addPasses(const scene::Camera& camera, AmbientOcclusionInputs inputs, const RenderPassSettings& passes, GraphTextureHandle& output) override
	{
		auto& graph = inputs.targets.graph;
		const auto& size = graph.getTexture(inputs.targets.depth)->desc;
		const auto normal = inputs.targets.colors[1];
		PROFILE_CPU("Raster SSAO");
		const AmbientOcclusionConstants constants = {
			camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix(),
			passes.ambient_occlusion.ssao_radius, passes.ambient_occlusion.ssao_power, passes.ambient_occlusion.ssao_noise_pattern,
			std::clamp(passes.ambient_occlusion.ssao_sample_count, kMinSsaoSampleCount, kMaxSsaoSampleCount)
		};
		const auto source = inputs.targets.depth;
		ITexture::Desc desc{ size.width, size.height, 1, 1, kAmbientOcclusionFormat };
		desc.render_target = true;
		const auto raw = graph.createTexture("Raster SSAO raw", desc, EGpuMemoryGroup::kAO);
		const bool filter = passes.ambient_occlusion.blur;
		const auto result = filter ? graph.createTexture("Raster SSAO filtered", desc, EGpuMemoryGroup::kAO) : raw;
		if (!graph.addPass("Raster SSAO", [&](RenderGraphBuilder& builder)
		{
			inputs.declare(builder);
			builder.read(normal);
			builder.read(source, EResourceState::kShaderResource);
			builder.write(raw, EResourceState::kRenderTarget);
		}, [=, this](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			auto& target = context.getTexture(raw);
			commands.setRenderTarget(target);
			commands.setPipelineState(pipeline_state_);
			commands.setFullscreenViewport(target);
			commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&context.getTexture(source)), DescriptorResource::textureSRV(&context.getTexture(normal)) });
			commands.setGraphicsRoot32BitConstants(1, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t), &constants);
			commands.draw(3, 0);
		})) return false;
		if (filter && !graph.addPass("Raster SSAO blur", [&](RenderGraphBuilder& builder)
		{
			inputs.declare(builder);
			builder.read(normal);
			builder.read(source);
			builder.read(raw, EResourceState::kShaderResource);
			builder.write(result, EResourceState::kRenderTarget);
		}, [=, this](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			auto& target = context.getTexture(raw);
			auto& output = context.getTexture(result);
			commands.setRenderTarget(output);
			commands.setPipelineState(blur_pipeline_state_);
			commands.setFullscreenViewport(output);
			commands.setDescriptorSet(0, {
				DescriptorResource::textureSRV(&target), DescriptorResource::textureSRV(&context.getTexture(source)), DescriptorResource::textureSRV(&context.getTexture(normal))
			});
			commands.setGraphicsRoot32BitConstants(1, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t), &constants);
			commands.draw(3, 0);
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
std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create<EAmbientOcclusion::kRaster>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc ao_desc = {};
	ao_desc.shader_state.shader_name = "lighting/ambientocclusion/ssao_raster";
	ao_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 2 } });
	ao_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t));
	ao_desc.output_merger_state.addRenderTarget(kAmbientOcclusionFormat);
	ao_desc.output_merger_state.depth_stencil.depth_enable = false;
	ao_desc.output_merger_state.depth_stencil.depth_write = false;
	GraphicsPipelineDesc blur_desc = ao_desc;
	blur_desc.shader_state.shader_name = "lighting/ambientocclusion/ssao_blur";
	blur_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 3 } });
	IPipelineState* ao_pipeline_state = pipeline_state_manager.createPipelineState(ao_desc);
	ASSERT_MSG_RETURN_NULL(ao_pipeline_state, "Failed to create the raster SSAO pipeline");
	IPipelineState* blur_pipeline_state = pipeline_state_manager.createPipelineState(blur_desc);
	ASSERT_MSG_RETURN_NULL(blur_pipeline_state, "Failed to create the raster SSAO blur pipeline");
	return std::make_unique<RasterAmbientOcclusionPass>(render_device, *ao_pipeline_state, *blur_pipeline_state);
}

}  // namespace render
