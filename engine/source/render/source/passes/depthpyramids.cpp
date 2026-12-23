#include "rendergraph/framegraph.hpp"
#include "depthpyramids.hpp"

#include "passes/lighting/lightingplan.hpp"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/log.h>

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <utility>


namespace render {

DepthPyramids::DepthPyramids(IRenderDevice& device)
	: device_(device)
{}


void DepthPyramids::initialize(Chain& chain)
{
	chain.initialized = true;
	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "common/screenspace/screen_space_depth_pyramid";
	auto& pipelines = device_.getPipelineStateManager();
	if (!copy_)
	{
		desc.shader_state.addDefine(L"DEPTH_PYRAMID_COPY", L"1");
		desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
		copy_ = pipelines.createPipelineState(desc);
		if (!copy_)
		{
			return;
		}
		desc.shader_state.defines.clear();
	}
	if (chain.reduction == Reduction::kFarthest)
	{
		desc.shader_state.addDefine(L"DEPTH_PYRAMID_MAX", L"1");
	}
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	chain.reduce = pipelines.createPipelineState(desc);
}


bool DepthPyramids::addOcclusion(FrameGraph& targets)
{
	// A prepass footprint can reject a draw only when its farthest sample is in front.
	return addPass(targets, occlusion_, "GPU occlusion depth hierarchy");
}


bool DepthPyramids::addScreenSpace(FrameGraph& targets, const LightingPaths& paths)
{
	if (!paths.ssgi_hierarchy && !paths.ssr_hierarchy)
	{
		return true;
	}

	// Both screen-space traces use the nearest surface from the completed G-buffer.
	const char* name = paths.ssgi_hierarchy ? (paths.hybrid_diffuse ? "Indirect Diffuse/Depth hierarchy" : "SSGI depth hierarchy")
		: "SSR depth hierarchy";
	return addPass(targets, screen_, name);
}


bool DepthPyramids::addPass(FrameGraph& targets, Chain& chain, const char* name)
{
	if (!chain.initialized)
	{
		initialize(chain);
	}
	if (!chain.reduce)
	{
		return true;
	}

	ITexture::Desc desc{};
	auto& graph = targets.graph;
	const auto& source = graph.getTexture(targets.depth)->desc;
	desc.width = source.width;
	desc.height = source.height;
	desc.mipCount = std::bit_width(std::max(desc.width, desc.height));
	desc.format = ETextureFormat::kR32_Float;
	desc.unordered_access = true;
	const bool occlusion = chain.reduction == Reduction::kFarthest;
	const auto pyramid = graph.createTexture(occlusion ? "OcclusionDepthHierarchy" : "ScreenSpaceDepthHierarchy", desc);
	(occlusion ? targets.occlusion_pyramid : targets.screen_pyramid) = pyramid;
	return graph.addPass(name, [&](RenderGraphBuilder& builder)
	{
		if (!occlusion)
		{
			builder.allowParallelRecording();
			// The screen hierarchy and the sun atlas have independent outputs.
			// Occlusion culling, in contrast, consumes its hierarchy immediately.
			char mode[8]{};
			size_t size = 0;
			if (targets.shadow_atlas && getenv_s(&size, mode, sizeof(mode), "BOREAL_ASYNC_DEPTH_PYRAMID") == 0 &&
				std::string_view(mode) == "1")
			{
				builder.setQueue(ECommandListType::kCompute);
				builder.overlapWithWriter(*targets.shadow_atlas);
			}
		}
		builder.read(targets.depth, EResourceState::kShaderResource);
		builder.write(pyramid, EResourceState::kUnorderedAccess);
	}, [this, &chain, &targets, pyramid, occlusion](RenderGraphContext& context)
	{
		auto& commands = context.commands;
		auto& depth = context.getTexture(targets.depth);
		auto* texture = &context.getTexture(pyramid);
		commands.setPipelineState(*copy_);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&depth), DescriptorResource::textureUAV(*texture) });
		bool success = !commands.hasDescriptorBindingFailure();
		if (success)
		{
			commands.dispatch((depth.getWidth() + 7) / 8, (depth.getHeight() + 7) / 8, 1);
		}
		commands.setPipelineState(*chain.reduce);
		for (uint32_t mip = 1; mip < texture->getDesc().mipCount && success; ++mip)
		{
			commands.setDescriptorSet(0, {
				DescriptorResource::textureUAV(*texture, mip - 1), DescriptorResource::textureUAV(*texture, mip) });
			success = !commands.hasDescriptorBindingFailure();
			if (success)
			{
				const uint32_t width = std::max(1u, depth.getWidth() >> mip);
				const uint32_t height = std::max(1u, depth.getHeight() >> mip);
				commands.dispatch((width + 7) / 8, (height + 7) / 8, 1);
			}
		}
		if (success) (occlusion ? targets.occlusion_depth : targets.screen_depth) = texture;
	});
}

}  // namespace render
