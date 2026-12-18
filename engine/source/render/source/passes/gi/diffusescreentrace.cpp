#include "diffusescreentrace.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>

#include <algorithm>
#include <cmath>


namespace render {

namespace {

struct Constants
{
	math::Matrix4x4 view_projection;
	uint32_t width;
	uint32_t height;
	uint32_t ray_count;
	uint32_t first_ray;
	float near_plane;
	float far_plane;
	float max_distance;
	uint32_t pyramid_mips;
};

static_assert(sizeof(Constants) == 24 * sizeof(uint32_t));
constexpr uint32_t kScreenHitStride = 2 * sizeof(uint32_t);
constexpr uint32_t kBatchRays = kSoftwareGiMaxTraceWidth * kSoftwareGiMaxTraceHeight;

}  // namespace


std::unique_ptr<DiffuseScreenTrace> DiffuseScreenTrace::create(IRenderDevice& device)
{
	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "gi/diffuse_screen_trace";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(Constants) / sizeof(uint32_t));
	IPipelineState* pipeline = device.getPipelineStateManager().createPipelineState(desc);
	desc.shader_state.shader_name = "gi/diffuse_hit_reprojection";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 4 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	IPipelineState* reproject = device.getPipelineStateManager().createPipelineState(desc);
	return pipeline && reproject ? std::unique_ptr<DiffuseScreenTrace>(new DiffuseScreenTrace(device, *pipeline, *reproject)) : nullptr;
}


DiffuseScreenTrace::DiffuseScreenTrace(IRenderDevice& device, IPipelineState& pipeline, IPipelineState& reproject)
	: device_(device)
	, pipeline_(pipeline)
	, reproject_(reproject)
{}


DiffuseScreenTrace::~DiffuseScreenTrace()
{
	if (hits_)
	{
		device_.getResourceManager().releaseBuffer(*hits_);
	}
}


bool DiffuseScreenTrace::prepare(uint32_t ray_count, FenceValue previous_fence)
{
	if (ray_count <= capacity_)
	{
		return hits_ != nullptr;
	}
	auto& resources = device_.getResourceManager();
	IBuffer* next = resources.createBuffer({ size_t{ray_count} * kScreenHitStride, 0, kScreenHitStride,
		EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
	if (!next)
	{
		return false;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*next, "DiffuseScreenHits");
	if (hits_)
	{
		if (previous_fence)
		{
			device_.waitForDirectQueue(previous_fence);
		}
		resources.releaseBuffer(*hits_);
	}
	hits_ = next;
	capacity_ = ray_count;
	return true;
}


float DiffuseScreenTrace::clampDistance(float distance, const ITexture* depth_pyramid)
{
	const float limit = depth_pyramid ? kMaxSsgiHierarchicalTraceDistance : kMaxSsgiTraceDistance;
	return std::isfinite(distance) ? std::clamp(distance, kMinSsgiTraceDistance, limit) : kDefaultSsgiTraceDistance;
}


bool DiffuseScreenTrace::execute(ICommandList& commands, const scene::Camera& camera, const ITexture& depth, const ITexture& geometric_normal,
	const ITexture* depth_pyramid, IBuffer& rays, uint32_t width, uint32_t height, uint32_t ray_count, float max_distance)
{
	PROFILE_GPU(commands, "SSGI screen hits");
	using State = EResourceState;
	commands.transitionBuffer(*hits_, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(pipeline_);
	const float distance = clampDistance(max_distance, depth_pyramid);
	bool success = true;
	for (uint32_t offset = 0; offset < ray_count && success; offset += kBatchRays)
	{
		const uint32_t count = std::min(kBatchRays, ray_count - offset);
		const Constants constants{ camera.getViewProjectionMatrix(), width, height, count, offset,
			camera.getNearPlane(), camera.getFarPlane(), distance, depth_pyramid ? depth_pyramid->getDesc().mipCount : 0u };
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&geometric_normal),
			DescriptorResource::textureSRV(depth_pyramid ? depth_pyramid : &depth),
			DescriptorResource::bufferUAV(&rays, offset, count), DescriptorResource::bufferUAV(hits_, offset, count) });
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		success = !commands.hasDescriptorBindingFailure();
		if (success)
		{
			commands.dispatch((count + 63) / 64, 1, 1);
		}
	}
	commands.bufferUavBarrier(rays);
	commands.transitionBuffer(*hits_, State::kUnorderedAccess, State::kCommon);
	return success;
}


void DiffuseScreenTrace::reproject(ICommandList& commands, const scene::Camera& camera, const ITexture& depth,
	const ITexture& geometric_normal, IBuffer& rays, const IBuffer& hits, const IBuffer& vertices, IBuffer& screen_hits,
	uint32_t width, uint32_t height,
	uint32_t first_ray, uint32_t ray_count)
{
	PROFILE_GPU(commands, "Reproject confirmed GI hits");
	using State = EResourceState;
	commands.transitionBuffer(screen_hits, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(reproject_);
	for (uint32_t offset = 0; offset < ray_count; offset += kBatchRays)
	{
		const uint32_t count = std::min(kBatchRays, ray_count - offset);
		const Constants constants{ camera.getViewProjectionMatrix(), width, height, count, first_ray + offset,
			camera.getNearPlane(), camera.getFarPlane(), 0.0f, 0 };
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&geometric_normal),
			DescriptorResource::bufferSRV(&hits, first_ray + offset, count), DescriptorResource::bufferSRV(&vertices),
			DescriptorResource::bufferUAV(&rays, first_ray + offset, count),
			DescriptorResource::bufferUAV(&screen_hits, first_ray + offset, count) });
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		if (commands.hasDescriptorBindingFailure())
		{
			break;
		}
		commands.dispatch((count + 63) / 64, 1, 1);
	}
	commands.bufferUavBarrier(rays);
	commands.transitionBuffer(screen_hits, State::kUnorderedAccess, State::kCommon);
}

}  // namespace render
