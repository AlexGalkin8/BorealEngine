#include "depthpyramids.hpp"

#include "lightingplan.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/log.h>

#include <algorithm>
#include <bit>


namespace render {

DepthPyramids::DepthPyramids(IRenderDevice& device)
	: device_(device)
{}


DepthPyramids::~DepthPyramids()
{
	release(occlusion_);
	release(screen_);
}


void DepthPyramids::initialize(Chain& chain)
{
	chain.initialized = true;
	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "screen_space_depth_pyramid";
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


void DepthPyramids::release(Chain& chain)
{
	if (!chain.texture)
	{
		return;
	}
	if (chain.last_use)
	{
		device_.waitForDirectQueue(chain.last_use);
	}
	device_.getResourceManager().releaseTexture(*chain.texture);
	chain.texture = nullptr;
	chain.last_use = 0;
}


void DepthPyramids::recordSubmission(FenceValue fence)
{
	for (Chain* chain : { &occlusion_, &screen_ })
	{
		if (chain->pending && fence)
		{
			chain->last_use = fence;
			chain->pending = false;
		}
	}
}


const ITexture* DepthPyramids::buildOcclusion(ITexture& depth)
{
	// A prepass footprint can reject a draw only when its farthest sample is in front.
	return build(occlusion_, depth, "GPU occlusion depth hierarchy");
}


ScreenSpaceDepth DepthPyramids::buildScreenSpace(ITexture& depth, const LightingPaths& paths)
{
	if (!paths.ssgi_hierarchy && !paths.ssr_hierarchy)
	{
		return {};
	}

	// Both screen-space traces use the nearest surface from the completed G-buffer.
	const char* name = paths.ssgi_hierarchy ? (paths.hybrid_diffuse ? "Indirect Diffuse/Depth hierarchy" : "SSGI depth hierarchy")
		: "SSR depth hierarchy";
	const ITexture* texture = build(screen_, depth, name);
	return { paths.ssgi_hierarchy ? texture : nullptr, paths.ssr_hierarchy ? texture : nullptr };
}


const ITexture* DepthPyramids::build(Chain& chain, ITexture& depth, const char* name)
{
	if (!chain.initialized)
	{
		initialize(chain);
	}
	if (!chain.reduce)
	{
		return nullptr;
	}

	if (!chain.texture || chain.texture->getWidth() != depth.getWidth() || chain.texture->getHeight() != depth.getHeight())
	{
		ITexture::Desc desc{};
		desc.width = depth.getWidth();
		desc.height = depth.getHeight();
		desc.mipCount = std::bit_width(std::max(desc.width, desc.height));
		desc.format = ETextureFormat::kR32_Float;
		desc.unordered_access = true;
		ITexture* replacement = device_.getResourceManager().createTexture(desc);
		if (!replacement)
		{
			LOG_WARNING("DepthPyramids", "Failed to allocate {} ({}x{}).", name, desc.width, desc.height);
			return nullptr;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*replacement, "{}",
			chain.reduction == Reduction::kFarthest ? "OcclusionDepthHierarchy" : "ScreenSpaceDepthHierarchy");
		release(chain);
		chain.texture = replacement;
	}

	using State = EResourceState;
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, name);
	commands.transitionTexture(depth, State::kDepthWrite, State::kShaderResource);
	commands.transitionTexture(*chain.texture, State::kShaderResource, State::kUnorderedAccess);
	commands.setPipelineState(*copy_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&depth), DescriptorResource::textureUAV(*chain.texture) });
	bool success = !commands.hasDescriptorBindingFailure();
	if (success)
	{
		commands.dispatch((depth.getWidth() + 7) / 8, (depth.getHeight() + 7) / 8, 1);
	}
	commands.setPipelineState(*chain.reduce);
	for (uint32_t mip = 1; mip < chain.texture->getDesc().mipCount && success; ++mip)
	{
		commands.textureUavBarrier(*chain.texture);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureUAV(*chain.texture, mip - 1), DescriptorResource::textureUAV(*chain.texture, mip) });
		success = !commands.hasDescriptorBindingFailure();
		if (success)
		{
			const uint32_t width = std::max(1u, depth.getWidth() >> mip);
			const uint32_t height = std::max(1u, depth.getHeight() >> mip);
			commands.dispatch((width + 7) / 8, (height + 7) / 8, 1);
		}
	}
	commands.transitionTexture(*chain.texture, State::kUnorderedAccess, State::kShaderResource);
	commands.transitionTexture(depth, State::kShaderResource, State::kDepthWrite);
	device_.submitCommandList(commands);
	chain.pending = true;
	return success ? chain.texture : nullptr;
}

}  // namespace render
