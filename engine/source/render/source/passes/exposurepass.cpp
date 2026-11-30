#include "exposurepass.hpp"

#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/profiler.h>


namespace render {

namespace {

// Match the histogram dimensions in exposure_common.hlsli.
constexpr uint32_t kExposureBins = 64;
constexpr uint32_t kExposureGroups = 256;

}  // namespace


std::unique_ptr<ExposurePass> ExposurePass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	ComputePipelineDesc desc = {};
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	desc.shader_state.shader_name = "exposure_histogram";
	IPipelineState* histogram_pipeline = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(histogram_pipeline, "Failed to initialize exposure histogram pipeline");
	desc.shader_state.shader_name = "exposure_resolve";
	IPipelineState* resolve_pipeline = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(resolve_pipeline, "Failed to initialize exposure resolve pipeline");

	ITexture* histogram = nullptr;
	ITexture* target_ev = nullptr;
	FrameTargetResize targets(render_device.getResourceManager());
	ITexture::Desc texture_desc = {};
	texture_desc.width = kExposureBins;
	texture_desc.height = kExposureGroups;
	texture_desc.format = ETextureFormat::kR32_Float;
	texture_desc.unordered_access = true;
	targets.allocate(histogram, texture_desc, "ExposureHistogram");
	texture_desc.width = 1;
	texture_desc.height = 1;
	targets.allocate(target_ev, texture_desc, "ExposureTargetEv");
	ASSERT_MSG_RETURN_NULL(targets.apply(), "Failed to allocate exposure textures");
	return std::unique_ptr<ExposurePass>(new ExposurePass(render_device, *histogram_pipeline, *resolve_pipeline, *histogram, *target_ev));
}

ExposurePass::~ExposurePass()
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	resources.releaseTexture(histogram_);
	resources.releaseTexture(target_ev_);
}

const ITexture& ExposurePass::execute(const ITexture& scene_color_hdr) const
{
	PROFILE_CPU("Exposure");
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Exposure");
	commands.transitionTexture(histogram_, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
	commands.setPipelineState(histogram_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&scene_color_hdr), DescriptorResource::textureUAV(histogram_) });
	commands.dispatch(kExposureGroups, 1, 1);
	commands.transitionTexture(histogram_, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);

	commands.transitionTexture(target_ev_, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
	commands.setPipelineState(resolve_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&histogram_), DescriptorResource::textureUAV(target_ev_) });
	commands.dispatch(1, 1, 1);
	commands.transitionTexture(target_ev_, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
	return target_ev_;
}

ExposurePass::ExposurePass(IRenderDevice& render_device, IPipelineState& histogram_pipeline, IPipelineState& resolve_pipeline,
	ITexture& histogram, ITexture& target_ev)
	: render_device_(render_device)
	, histogram_pipeline_(histogram_pipeline)
	, resolve_pipeline_(resolve_pipeline)
	, histogram_(histogram)
	, target_ev_(target_ev)
{}

}  // namespace render
