#include "directlighting.hpp"

#include "passes/pointlightcullingpass.hpp"
#include "pointlightorder.hpp"
#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/scene/camera.h>

#include <algorithm>
#include <cmath>
#include <cstring>


namespace render {

struct PointLightConstants
{
	float position[3];
	float radius;
	float light_gain[3];
	uint32_t casts_shadows;
};

namespace {

struct PointLightSortConstants
{
	math::Vector3 eye;
	uint32_t count;
};
static_assert(sizeof(PointLightSortConstants) == 4 * sizeof(uint32_t));
static_assert(scene::kMaxPointLights == 1024);

constexpr uint32_t kMinTiledPointLights = 16;
static_assert(sizeof(PointLightConstants) == 32);

IBuffer* createStructuredUploadBuffer(GpuResourceManager& resources, size_t size, uint32_t stride)
{
	IBuffer::Desc desc = {};
	desc.size = size;
	desc.stride = stride;
	desc.usage = EBufferUsage::kStructured | EBufferUsage::kCpuWrite;
	return resources.createBuffer(desc);
}

}  // namespace


std::unique_ptr<DirectLighting> DirectLighting::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	std::unique_ptr<DirectLighting> pass(new DirectLighting(render_device));
	IBuffer::Desc index_desc = {};
	index_desc.size = scene::kMaxPointLights * sizeof(uint32_t);
	index_desc.usage = EBufferUsage::kTypedUint32 | EBufferUsage::kCpuWrite;
	GpuResourceManager& resources = render_device.getResourceManager();
	ComputePipelineDesc sort_desc = {};
	sort_desc.shader_state.shader_name = "point_light_sort";
	sort_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	sort_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PointLightSortConstants) / sizeof(uint32_t));
	pass->point_light_sort_pipeline_ = pipeline_state_manager.createPipelineState(sort_desc);
	pass->point_light_culling_pass_ = PointLightCullingPass::create(render_device, pipeline_state_manager);
	pass->point_tile_fallback_ = resources.createBuffer({ sizeof(uint32_t), 0, 0, EBufferUsage::kTypedUint32 | EBufferUsage::kCpuWrite });
	ASSERT_MSG_RETURN_NULL(pass->point_tile_fallback_, "Failed to allocate fallback point-light masks");
	const uint32_t empty_mask = 0;
	pass->point_tile_fallback_->upload(&empty_mask, sizeof(empty_mask));
	for (uint32_t index = 0; index < kBackBufferCount; ++index)
	{
		IBuffer*& lights = pass->point_light_buffers_[index];
		lights = createStructuredUploadBuffer(resources, scene::kMaxPointLights * sizeof(PointLightConstants), sizeof(PointLightConstants));
		ASSERT_MSG_RETURN_NULL(lights, "Failed to allocate deferred point lights");
		SET_RENDER_OBJECT_DEBUG_NAME(*lights, "DirectLighting {}", index);
		IBuffer*& order = pass->point_light_index_buffers_[index];
		order = resources.createBuffer(index_desc);
		ASSERT_MSG_RETURN_NULL(order, "Failed to allocate sorted point light indices");
		SET_RENDER_OBJECT_DEBUG_NAME(*order, "PointLightIndices {}", index);
		if (pass->point_light_sort_pipeline_)
		{
			IBuffer*& gpu_order = pass->gpu_point_light_index_buffers_[index];
			gpu_order = resources.createBuffer({ index_desc.size, 0, 0, EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess });
			if (gpu_order)
			{
				SET_RENDER_OBJECT_DEBUG_NAME(*gpu_order, "GpuPointLightIndices {}", index);
			}
		}
	}
	return pass;
}


DirectLighting::DirectLighting(IRenderDevice& render_device)
	: render_device_(render_device)
{}


DirectLighting::~DirectLighting()
{
	const FenceValue last_use = *std::max_element(frame_fences_.begin(), frame_fences_.end());
	if (last_use && !render_device_.isDirectQueueComplete(last_use))
	{
		render_device_.waitForDirectQueue(last_use);
	}
	auto& resources = render_device_.getResourceManager();
	if (point_tile_fallback_)
	{
		resources.releaseBuffer(*point_tile_fallback_);
	}
	for (uint32_t index = 0; index < kBackBufferCount; ++index)
	{
		for (IBuffer* buffer : { point_light_buffers_[index], point_light_index_buffers_[index], gpu_point_light_index_buffers_[index] })
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
	}
}


#ifndef BOREAL_DEPLOY
std::optional<PointLightCullingStats> DirectLighting::getPointLightCullingStats() const
{
	return point_light_culling_pass_ ? point_light_culling_pass_->getStats() : std::nullopt;
}
#endif


uint32_t DirectLighting::updateLights(std::span<const scene::PointLight> scene_lights, const PointShadowMaps& shadows,
	PointShadowSlots& slots)
{
	point_lights_.clear();
	uint32_t active_count = 0;
	slots.fill(0);
	point_lights_.reserve(scene_lights.size());
	for (uint32_t light_index = 0; light_index < scene_lights.size(); ++light_index)
	{
		const scene::PointLight& point = scene_lights[light_index];
		const bool active = isPointLightActive(point);
		active_count += active ? 1u : 0u;
		if (point.casts_shadows)
		{
			const auto shadow = std::find_if(shadows.begin(), shadows.end(),
				[&point](const PointShadowMap& map) { return map.light == &point; });
			if (shadow != shadows.end())
			{
				const uint32_t slot = static_cast<uint32_t>(shadow - shadows.begin());
				const uint32_t shift = (light_index % kPointShadowSlotsPerWord) * kPointShadowSlotBits;
				const uint32_t packed_slot = slot + 1;
				slots[light_index / kPointShadowSlotsPerWord] |= packed_slot << shift;
			}
		}
		point_lights_.push_back({
			{ point.position.x, point.position.y, point.position.z }, active ? point.radius : 0.0f,
			{ std::max(point.color.x, 0.0f) * point.intensity,
			  std::max(point.color.y, 0.0f) * point.intensity,
			  std::max(point.color.z, 0.0f) * point.intensity }, point.casts_shadows ? 1u : 0u,
		});
	}
	const size_t point_light_bytes = point_lights_.size() * sizeof(PointLightConstants);
	const bool point_lights_changed = point_lights_.size() != uploaded_point_lights_.size() ||
		(point_light_bytes != 0 && std::memcmp(point_lights_.data(), uploaded_point_lights_.data(), point_light_bytes) != 0);
	if (point_lights_changed)
	{
		if (point_light_bytes != 0)
		{
			PROFILE_CPU("Upload deferred point lights");
			// Camera-only frames share the current buffer. Recycle a version only after its last reader finishes.
			point_light_slot_ = (point_light_slot_ + 1) % kBackBufferCount;
			const FenceValue previous_light_use = point_light_fences_[point_light_slot_];
			if (previous_light_use != 0 && !render_device_.isDirectQueueComplete(previous_light_use))
			{
				render_device_.waitForDirectQueue(previous_light_use);
			}
			point_light_buffers_[point_light_slot_]->upload(point_lights_.data(), point_light_bytes);
		}
		uploaded_point_lights_.swap(point_lights_);
	}
	return active_count;
}


DirectLightingBindings DirectLighting::prepare(const scene::DirectionalLight& light, std::span<const scene::PointLight> scene_lights,
	const PointShadowMaps& shadows, const scene::Camera& camera, uint32_t width, uint32_t height,
	const RenderPassSettings& passes, ELightingModel lighting_model, bool diffuse_ibl_only)
{
	const uint32_t frame_slot = frame_slot_;
	const FenceValue previous_use = frame_fences_[frame_slot];
	if (previous_use && !render_device_.isDirectQueueComplete(previous_use))
	{
		render_device_.waitForDirectQueue(previous_use);
	}
	used_this_frame_ = true;
	PointShadowSlots slots;
	scene_lights = scene_lights.first(std::min<size_t>(scene_lights.size(), scene::kMaxPointLights));
	const uint32_t active_count = updateLights(scene_lights, shadows, slots);
	const uint32_t count = diffuse_ibl_only ? 0u : active_count;
	uint32_t columns = 0;
	const IBuffer& point_light_buffer = *point_light_buffers_[point_light_slot_];
	const IBuffer& point_light_index_buffer = sortPointLights(point_light_buffer, camera.getPosition(),
		scene_lights, count, frame_slot, passes.geometry.gpu_sorting);
	const IBuffer* point_tile_buffer = point_tile_fallback_;
	if (passes.direct.tiled_point_lights && point_light_culling_pass_ && count >= kMinTiledPointLights)
	{
		const PointLightCullingOutput culling = point_light_culling_pass_->execute(camera, point_light_buffer, point_light_index_buffer,
			count, width, height, frame_slot);
		if (culling.masks)
		{
			point_tile_buffer = culling.masks;
			columns = culling.columns;
		}
	}
#ifndef BOREAL_DEPLOY
	point_light_tile_masks_ = columns != 0 ? point_tile_buffer : nullptr;
	point_light_culling_status_ = ERenderPassStatus::kDisabled;
	if (passes.direct.tiled_point_lights)
	{
		point_light_culling_status_ = ERenderPassStatus::kScheduled;
		if (diffuse_ibl_only)
		{
			point_light_culling_status_ = ERenderPassStatus::kDebugView;
		}
		else if (count < kMinTiledPointLights)
		{
			point_light_culling_status_ = ERenderPassStatus::kTooFewLights;
		}
		else if (columns == 0)
		{
			point_light_culling_status_ = ERenderPassStatus::kGpuFallback;
		}
	}
	point_light_sort_status_ = !passes.geometry.gpu_sorting ? ERenderPassStatus::kDisabled : ERenderPassStatus::kNothingToSort;
	if (passes.geometry.gpu_sorting && count > 1)
	{
		point_light_sort_status_ = &point_light_index_buffer == gpu_point_light_index_buffers_[frame_slot]
			? ERenderPassStatus::kScheduled : ERenderPassStatus::kGpuFallback;
	}
	if (point_light_culling_pass_ && columns == 0)
	{
		point_light_culling_pass_->resetStats();
	}
#endif
	DirectLightingBindings bindings{ point_light_buffer, point_light_index_buffer, *point_tile_buffer, count, columns, shadows };
	bindings.slots = slots;
	bindings.directional.lighting_model = lighting_model;
	if (!diffuse_ibl_only && light.enabled && light.intensity > 0.0f && light.direction_to_light.lengthSq() > 0.0f)
	{
		const math::Vector3 direction = light.direction_to_light.normalize();
		bindings.directional = {
			{ direction.x, direction.y, direction.z }, lighting_model,
			{ std::max(light.color.x, 0.0f) * light.intensity,
			  std::max(light.color.y, 0.0f) * light.intensity,
			  std::max(light.color.z, 0.0f) * light.intensity }, 1,
		};
	}
	for (uint32_t index = 0; index < scene::kMaxPointShadowMaps; ++index)
	{
		const PointShadowMap& shadow = shadows[index];
		bindings.near_planes[index] = shadow.near_plane;
		if (passes.shadows.point_filtering && passes.shadows.point_pcss && shadow.light && std::isfinite(shadow.light->source_radius))
		{
			bindings.source_radii[index] = std::clamp(shadow.light->source_radius, 0.0f, shadow.light->radius);
		}
	}
	return bindings;
}


void DirectLighting::recordSubmission(FenceValue fence)
{
	if (!used_this_frame_ || !fence)
	{
		return;
	}
	used_this_frame_ = false;
	frame_fences_[frame_slot_] = fence;
#ifndef BOREAL_DEPLOY
	if (point_light_culling_pass_)
	{
		point_light_culling_pass_->recordStatsSubmission(frame_slot_, fence);
	}
#endif
	point_light_fences_[point_light_slot_] = fence;
	frame_slot_ = (frame_slot_ + 1) % kBackBufferCount;
}


const IBuffer& DirectLighting::sortPointLights(const IBuffer& lights, const math::Vector3& eye,
	std::span<const scene::PointLight> scene_lights, uint32_t count, uint32_t frame_slot, bool use_gpu)
{
	if (use_gpu && gpu_point_light_index_buffers_[frame_slot] && count > 1)
	{
		IBuffer& output = *gpu_point_light_index_buffers_[frame_slot];
		ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Point light sort");
		commands.setPipelineState(*point_light_sort_pipeline_);
		commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&lights), DescriptorResource::bufferUAV(&output) });
		const bool bound = !commands.hasDescriptorBindingFailure();
		if (bound)
		{
			PROFILE_GPU(commands, "Sort point lights by distance");
			const PointLightSortConstants constants{ eye, static_cast<uint32_t>(scene_lights.size()) };
			commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
			commands.transitionBuffer(output, EResourceState::kCommon, EResourceState::kUnorderedAccess);
			commands.dispatch(1, 1, 1);
			commands.transitionBuffer(output, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
		}
		render_device_.submitCommandList(commands);
		if (bound)
		{
			return output;
		}
	}

	IBuffer& output = *point_light_index_buffers_[frame_slot];
	if (count != 0)
	{
		buildPointLightOrder(scene_lights, eye, fallback_point_light_order_);
		output.upload(fallback_point_light_order_.data(), fallback_point_light_order_.size() * sizeof(uint32_t));
	}
	return output;
}

}  // namespace render
