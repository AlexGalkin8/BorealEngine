#include "adaptiveraysampling.hpp"

#include "softwaregipass.hpp"
#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/render/debug/gpuprofiler.h>
#include <engine/scene/camera.h>


namespace render {

namespace {

struct AdaptiveRayConstants
{
	uint32_t width;
	uint32_t height;
	uint32_t phase;
	uint32_t use_ssr;
	float near_plane;
	float far_plane;
	uint32_t ray_count;
};

static_assert(sizeof(AdaptiveRayConstants) == 7 * sizeof(uint32_t));
using State = EResourceState;

}  // namespace


std::unique_ptr<AdaptiveRaySampling> AdaptiveRaySampling::create(IRenderDevice& device, bool specular)
{
	const auto make_pipeline = [&](const wchar_t* define, uint32_t srv_count, bool specular_classification = false, bool large_blocks = false)
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "gi/adaptive_ray_sampling";
		if (define)
		{
			desc.shader_state.addDefine(define, L"1");
		}
		if (specular_classification)
		{
			desc.shader_state.addDefine(L"ADAPTIVE_SPECULAR", L"1");
		}
		if (large_blocks)
		{
			desc.shader_state.addDefine(L"ADAPTIVE_LARGE_BLOCKS", L"1");
		}
		desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, srv_count }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
		desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(AdaptiveRayConstants) / sizeof(uint32_t));
		return device.getPipelineStateManager().createPipelineState(desc);
	};
	IPipelineState* classify = make_pipeline(L"ADAPTIVE_CLASSIFY", specular ? 8u : 3u, specular);
	IPipelineState* classify_large = make_pipeline(L"ADAPTIVE_CLASSIFY", specular ? 8u : 3u, specular, true);
	IPipelineState* mask = make_pipeline(L"ADAPTIVE_MASK_RAYS", 1);
	IPipelineState* reconstruct = make_pipeline(nullptr, 1);
	return classify && classify_large && mask && reconstruct
		? std::unique_ptr<AdaptiveRaySampling>(new AdaptiveRaySampling(device, *classify, *classify_large, *mask, *reconstruct)) : nullptr;
}


AdaptiveRaySampling::AdaptiveRaySampling(IRenderDevice& device, IPipelineState& classify, IPipelineState& classify_large,
	IPipelineState& mask, IPipelineState& reconstruct)
	: device_(device)
	, classify_(classify)
	, classify_large_(classify_large)
	, mask_(mask)
	, reconstruct_(reconstruct)
{}


AdaptiveRaySampling::~AdaptiveRaySampling()
{
	if (representatives_)
	{
		device_.getResourceManager().releaseBuffer(*representatives_);
	}
}


bool AdaptiveRaySampling::prepare(uint32_t width, uint32_t height, FenceValue previous_fence)
{
	if (representatives_ && width_ == width && height_ == height)
	{
		return true;
	}
	auto& resources = device_.getResourceManager();
	IBuffer* next = resources.createBuffer({ size_t{width} * height * sizeof(uint32_t), 0, sizeof(uint32_t),
		EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
	if (!next)
	{
		return false;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*next, "AdaptiveRayRepresentatives");
	if (representatives_)
	{
		if (previous_fence != 0)
		{
			device_.waitForDirectQueue(previous_fence);
		}
		resources.releaseBuffer(*representatives_);
	}
	representatives_ = next;
	width_ = width;
	height_ = height;
	return true;
}


bool AdaptiveRaySampling::classify(ICommandList& commands, const scene::Camera& camera, const ITexture& depth, const ITexture& normal,
	const ITexture& geometric_normal, uint32_t phase, uint32_t max_block_size, const SoftwareGiReceivers* specular_receivers) const
{
	PROFILE_GPU(commands, "Classify adaptive ray receivers");
	commands.transitionBuffer(*representatives_, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(max_block_size == 4 ? classify_large_ : classify_);
	const auto depth_srv = DescriptorResource::textureSRV(&depth);
	const auto normal_srv = DescriptorResource::textureSRV(&normal);
	const auto geometric_srv = DescriptorResource::textureSRV(&geometric_normal);
	const auto output = DescriptorResource::bufferUAV(representatives_);
	if (specular_receivers)
	{
		const auto& receivers = *specular_receivers;
		commands.setDescriptorSet(0, { depth_srv, normal_srv, geometric_srv, DescriptorResource::textureSRV(&receivers.base_color),
			DescriptorResource::textureSRV(&receivers.material), DescriptorResource::textureSRV(&receivers.emissive),
			DescriptorResource::textureSRV(&receivers.specular),
			DescriptorResource::textureSRV(receivers.ssr_hits ? receivers.ssr_hits : &receivers.specular),
			output });
	}
	else
	{
		commands.setDescriptorSet(0, { depth_srv, normal_srv, geometric_srv, output });
	}
	const AdaptiveRayConstants constants{ width_, height_, phase, specular_receivers && specular_receivers->ssr_hits ? 1u : 0u,
		camera.getNearPlane(), camera.getFarPlane(), 0u };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	const uint32_t group_extent = 8 * max_block_size;
	commands.dispatch((width_ + group_extent - 1) / group_extent, (height_ + group_extent - 1) / group_extent, 1);
	commands.transitionBuffer(*representatives_, State::kUnorderedAccess, State::kCommon);
	return !commands.hasDescriptorBindingFailure();
}


bool AdaptiveRaySampling::mask(ICommandList& commands, IBuffer& rays, uint32_t first_ray, uint32_t ray_count) const
{
	PROFILE_GPU(commands, "Mask adaptive rays");
	commands.transitionBuffer(*representatives_, State::kCommon, State::kShaderResource);
	commands.bufferUavBarrier(rays);
	commands.setPipelineState(mask_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(representatives_), DescriptorResource::bufferUAV(&rays, first_ray, ray_count) });
	const AdaptiveRayConstants constants{ width_, height_, 0, 0, 0.0f, 0.0f, ray_count };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.dispatch((width_ * height_ + 63) / 64, 1, 1);
	commands.bufferUavBarrier(rays);
	commands.transitionBuffer(*representatives_, State::kShaderResource, State::kCommon);
	return !commands.hasDescriptorBindingFailure();
}


bool AdaptiveRaySampling::reconstruct(ICommandList& commands, IBuffer& radiance) const
{
	PROFILE_GPU(commands, "Reconstruct adaptive radiance");
	commands.transitionBuffer(*representatives_, State::kCommon, State::kShaderResource);
	commands.transitionBuffer(radiance, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(reconstruct_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(representatives_), DescriptorResource::bufferUAV(&radiance) });
	const AdaptiveRayConstants constants{ width_, height_, 0, 0, 0.0f, 0.0f, 0 };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.dispatch((width_ * height_ + 63) / 64, 1, 1);
	commands.transitionBuffer(radiance, State::kUnorderedAccess, State::kCommon);
	commands.transitionBuffer(*representatives_, State::kShaderResource, State::kCommon);
	return !commands.hasDescriptorBindingFailure();
}

}  // namespace render
