#include "ambientocclusionpass.hpp"

#include "deferredrenderformats.hpp"

#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"

#include "pipelinestatemanager.hpp"

#include <engine/scene/camera.h>


namespace render {

namespace {

struct AmbientOcclusionConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 view_projection;
};

static_assert(sizeof(AmbientOcclusionConstants) == 32 * sizeof(uint32_t));


class RasterAmbientOcclusionPass final : public IAmbientOcclusionPass
{
public:
	RasterAmbientOcclusionPass(IRenderDevice& render_device, IPipelineState& pipeline_state)
		: render_device_(render_device)
		, pipeline_state_(pipeline_state)
	{}

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) override
	{
		ITexture::Desc desc = {};
		desc.width = width;
		desc.height = height;
		desc.format = kAmbientOcclusionFormat;
		desc.render_target = true;
		targets.allocate(output_, desc, "AmbientOcclusion");
	}

	void execute(const scene::Camera& camera, ITexture& depth, const ITexture& world_normal) const override
	{
		const AmbientOcclusionConstants constants = {
			camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix()
		};
		ITexture& target = getOutput();
		ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "SSAO");
		commands.transitionTexture(depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		commands.transitionTexture(target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		commands.setRenderTarget(target);
		commands.setPipelineState(pipeline_state_);
		commands.setFullscreenViewport(target);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&world_normal) });
		commands.setGraphicsRoot32BitConstants(1, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t), &constants);
		commands.draw(3, 0);
		commands.transitionTexture(target, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		commands.transitionTexture(depth, EResourceState::kShaderResource, EResourceState::kDepthWrite);
		render_device_.submitCommandList(commands);
	}

	ITexture& getOutput() const override { return *output_; }

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	ITexture* output_ = nullptr;
};

class ComputeAmbientOcclusionPass final : public IAmbientOcclusionPass
{
public:
	ComputeAmbientOcclusionPass(IRenderDevice& render_device, IPipelineState& pipeline_state)
		: render_device_(render_device)
		, pipeline_state_(pipeline_state)
	{}

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) override
	{
		ITexture::Desc desc = {};
		desc.width = width;
		desc.height = height;
		desc.format = kComputeAmbientOcclusionFormat;
		desc.unordered_access = true;
		targets.allocate(output_, desc, "ComputeAmbientOcclusion");
	}

	void execute(const scene::Camera& camera, ITexture& depth, const ITexture& world_normal) const override
	{
		const AmbientOcclusionConstants constants = {
			camera.buildInverseViewProjection(camera.getPosition()), camera.getViewProjectionMatrix()
		};
		ITexture& target = getOutput();
		ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Compute SSAO");
		commands.transitionTexture(depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		commands.transitionTexture(target, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
		commands.setPipelineState(pipeline_state_);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&world_normal), DescriptorResource::textureUAV(target)
		});
		commands.setComputeRoot32BitConstants(1, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t), &constants);
		// Match the thread group size declared in ssao_compute.hlsl.
		constexpr uint32_t kGroupSize = 8;
		commands.dispatch((target.getWidth() + kGroupSize - 1) / kGroupSize, (target.getHeight() + kGroupSize - 1) / kGroupSize, 1);
		commands.transitionTexture(target, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
		commands.transitionTexture(depth, EResourceState::kShaderResource, EResourceState::kDepthWrite);
		render_device_.submitCommandList(commands);
	}

	ITexture& getOutput() const override { return *output_; }

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	ITexture* output_ = nullptr;
};

}  // namespace


template<>
std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create<EAmbientOcclusion::kRaster>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc ao_desc = {};
	ao_desc.shader_state.shader_name = "ssao";
	ao_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 2 } });
	ao_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(AmbientOcclusionConstants) / sizeof(uint32_t));
	ao_desc.output_merger_state.addRenderTarget(kAmbientOcclusionFormat);
	ao_desc.output_merger_state.depth_stencil.depth_enable = false;
	ao_desc.output_merger_state.depth_stencil.depth_write = false;
	return std::make_unique<RasterAmbientOcclusionPass>(render_device, pipeline_state_manager.createPipelineState(ao_desc));
}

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
	return std::make_unique<ComputeAmbientOcclusionPass>(render_device, *pipeline_state);
}

std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, EAmbientOcclusion implementation)
{
	return implementation == EAmbientOcclusion::kCompute
		? create<EAmbientOcclusion::kCompute>(render_device, pipeline_state_manager)
		: create<EAmbientOcclusion::kRaster>(render_device, pipeline_state_manager);
}

}  // namespace render
