#include "screenspacedepthpyramid.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/log.h>

#include <algorithm>
#include <bit>


namespace render {

std::unique_ptr<ScreenSpaceDepthPyramid> ScreenSpaceDepthPyramid::create(IRenderDevice& device, bool farthest_depth)
{
	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "screen_space_depth_pyramid";
	desc.shader_state.addDefine(L"DEPTH_PYRAMID_COPY", L"1");
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	IPipelineState* copy = device.getPipelineStateManager().createPipelineState(desc);
	desc.shader_state.defines.clear();
	if (farthest_depth)
	{
		desc.shader_state.addDefine(L"DEPTH_PYRAMID_MAX", L"1");
	}
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	IPipelineState* reduce = device.getPipelineStateManager().createPipelineState(desc);
	return copy && reduce ? std::unique_ptr<ScreenSpaceDepthPyramid>(new ScreenSpaceDepthPyramid(device, *copy, *reduce, farthest_depth)) : nullptr;
}


ScreenSpaceDepthPyramid::ScreenSpaceDepthPyramid(IRenderDevice& device, IPipelineState& copy, IPipelineState& reduce, bool farthest_depth)
	: device_(device)
	, copy_(copy)
	, reduce_(reduce)
	, farthest_depth_(farthest_depth)
{}


ScreenSpaceDepthPyramid::~ScreenSpaceDepthPyramid()
{
	if (pyramid_)
	{
		if (last_use_)
		{
			device_.waitForDirectQueue(last_use_);
		}
		device_.getResourceManager().releaseTexture(*pyramid_);
	}
}


const ITexture* ScreenSpaceDepthPyramid::execute(ITexture& depth, const char* name)
{
	if (!pyramid_ || pyramid_->getWidth() != depth.getWidth() || pyramid_->getHeight() != depth.getHeight())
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
			LOG_WARNING("SSGI", "Failed to allocate the screen-space depth hierarchy.");
			return nullptr;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*replacement, "{}", farthest_depth_ ? "OcclusionDepthHierarchy" : "ScreenSpaceDepthHierarchy");
		if (pyramid_)
		{
			if (last_use_)
			{
				device_.waitForDirectQueue(last_use_);
			}
			device_.getResourceManager().releaseTexture(*pyramid_);
		}
		pyramid_ = replacement;
	}

	using State = EResourceState;
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, name);
	commands.transitionTexture(depth, State::kDepthWrite, State::kShaderResource);
	commands.transitionTexture(*pyramid_, State::kShaderResource, State::kUnorderedAccess);
	commands.setPipelineState(copy_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&depth), DescriptorResource::textureUAV(*pyramid_) });
	bool success = !commands.hasDescriptorBindingFailure();
	if (success)
	{
		commands.dispatch((depth.getWidth() + 7) / 8, (depth.getHeight() + 7) / 8, 1);
	}
	commands.setPipelineState(reduce_);
	for (uint32_t mip = 1; mip < pyramid_->getDesc().mipCount && success; ++mip)
	{
		commands.textureUavBarrier(*pyramid_);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureUAV(*pyramid_, mip - 1), DescriptorResource::textureUAV(*pyramid_, mip) });
		success = !commands.hasDescriptorBindingFailure();
		if (success)
		{
			const uint32_t width = std::max(1u, depth.getWidth() >> mip);
			const uint32_t height = std::max(1u, depth.getHeight() >> mip);
			commands.dispatch((width + 7) / 8, (height + 7) / 8, 1);
		}
	}
	commands.transitionTexture(*pyramid_, State::kUnorderedAccess, State::kShaderResource);
	commands.transitionTexture(depth, State::kShaderResource, State::kDepthWrite);
	device_.submitCommandList(commands);
	return success ? pyramid_ : nullptr;
}

}  // namespace render
