#include "pointlightcullingpass.hpp"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/profiler.h>
#include <engine/scene/camera.h>

#include <utility>


namespace render {

namespace {

constexpr uint32_t kTileSize = 32;
constexpr uint32_t kMaskBits = 32;

struct PointLightCullingConstants
{
	math::Matrix4x4 view;
	math::Vector3 camera_position;
	float near_plane;
	math::Vector4 projection_scale_offset;
	uint32_t dimensions[2];
	uint32_t tile_dimensions[2];
	uint32_t light_count;
	float far_plane;
};

static_assert(sizeof(PointLightCullingConstants) == 30 * sizeof(uint32_t));

}  // namespace


std::unique_ptr<PointLightCullingPass> PointLightCullingPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	ComputePipelineDesc desc = {};
	desc.shader_state.shader_name = "point_light_culling";
#ifndef BOREAL_DEPLOY
	desc.shader_state.addDefine(L"BOREAL_POINT_LIGHT_CULLING_STATS", L"1");
#endif
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 2 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PointLightCullingConstants) / sizeof(uint32_t));
	IPipelineState* pipeline = pipeline_state_manager.createPipelineState(desc);
	return pipeline ? std::unique_ptr<PointLightCullingPass>(new PointLightCullingPass(render_device, *pipeline)) : nullptr;
}


PointLightCullingOutput PointLightCullingPass::execute(const scene::Camera& camera, const IBuffer& lights, const IBuffer& sorted_indices,
	uint32_t light_count, uint32_t width, uint32_t height, uint32_t slot)
{
	PROFILE_CPU("Point light culling");
	const uint32_t columns = (width + kTileSize - 1) / kTileSize;
	const uint32_t rows = (height + kTileSize - 1) / kTileSize;
	const uint32_t words_per_tile = (light_count + kMaskBits - 1) / kMaskBits;
	const size_t mask_bytes = size_t(columns) * rows * words_per_tile * sizeof(uint32_t);
	if (mask_bytes == 0)
	{
		return {};
	}

	UniqueBuffer& masks = masks_[slot];
	GpuResourceManager& resources = render_device_.getResourceManager();
#ifndef BOREAL_DEPLOY
	collectStats();
	const size_t bytes = mask_bytes + sizeof(uint32_t);
#else
	const size_t bytes = mask_bytes;
#endif
	if (!masks || masks->getDesc().size < bytes)
	{
		auto replacement = resources.createUniqueBuffer({ bytes, 0, 0, EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess },
			EGpuMemoryGroup::kLighting);
		if (!replacement)
		{
			return {};
		}
		masks = std::move(replacement);
		SET_RENDER_OBJECT_DEBUG_NAME(*masks, "PointLightTileMasks {}", slot);
	}

	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Point light culling");
	commands.setPipelineState(pipeline_state_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&lights), DescriptorResource::bufferSRV(&sorted_indices),
		DescriptorResource::bufferUAV(masks.get()) });
	if (commands.hasDescriptorBindingFailure())
	{
		render_device_.submitCommandList(commands);
		return {};
	}

	commands.requireBufferState(*masks, EResourceState::kUnorderedAccess);
	if (!commands.clearBufferUavUint(*masks, 0))
	{
		render_device_.submitCommandList(commands);
		return {};
	}
	commands.bufferUavBarrier(*masks);
	const math::Matrix4x4& projection = camera.getProjectionMatrix();
	const PointLightCullingConstants constants = { camera.getViewMatrix(), camera.getPosition(), camera.getNearPlane(),
		{ projection.m00, projection.m11, projection.m02, projection.m12 }, { width, height }, { columns, rows },
		light_count, camera.getFarPlane() };
	commands.setComputeRoot32BitConstants(1, sizeof(PointLightCullingConstants) / sizeof(uint32_t), &constants);
	commands.dispatch(light_count, 1, 1);
#ifndef BOREAL_DEPLOY
	Readback& readback = readbacks_[slot];
	if (!readback.buffer)
	{
		readback.buffer = resources.createUniqueBuffer({ sizeof(uint32_t), 0, 0, EBufferUsage::kCpuRead }, EGpuMemoryGroup::kLighting);
	}
	if (readback.buffer)
	{
		commands.requireBufferState(*masks, EResourceState::kCopySrc);
		commands.copyBufferToReadback(*masks, *readback.buffer, sizeof(uint32_t), mask_bytes);
		readback.fence = 0;
		readback.checked_lights = light_count;
	}
#endif
	commands.requireBufferState(*masks, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
	return { masks.get(), columns };
}


#ifndef BOREAL_DEPLOY
void PointLightCullingPass::recordStatsSubmission(uint32_t slot, FenceValue fence)
{
	Readback& readback = readbacks_[slot];
	if (readback.checked_lights != 0 && readback.fence == 0)
	{
		readback.fence = fence;
	}
}


void PointLightCullingPass::resetStats()
{
	stats_.reset();
	for (Readback& readback : readbacks_)
	{
		readback.checked_lights = 0;
	}
}
#endif


PointLightCullingPass::PointLightCullingPass(IRenderDevice& render_device, IPipelineState& pipeline_state)
	: render_device_(render_device)
	, pipeline_state_(pipeline_state)
{}

#ifndef BOREAL_DEPLOY
void PointLightCullingPass::collectStats()
{
	const Readback* newest = nullptr;
	for (const Readback& readback : readbacks_)
	{
		if (readback.checked_lights != 0 && readback.fence != 0 && (!newest || readback.fence > newest->fence) &&
			render_device_.isDirectQueueComplete(readback.fence))
		{
			newest = &readback;
		}
	}
	if (!newest)
	{
		return;
	}

	uint32_t lights_in_tiles = 0;
	if (newest->buffer->read(&lights_in_tiles, sizeof(lights_in_tiles)))
	{
		stats_ = PointLightCullingStats{ newest->checked_lights, lights_in_tiles };
	}
	for (Readback& readback : readbacks_)
	{
		if (readback.fence <= newest->fence)
		{
			readback.checked_lights = 0;
		}
	}
}
#endif

}  // namespace render
