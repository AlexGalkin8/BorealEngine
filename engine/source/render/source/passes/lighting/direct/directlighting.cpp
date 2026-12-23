#include "../../../../../../shaders/shared/point_light.hlsli"

#include "rendergraph/framegraph.hpp"
#include "directlighting.hpp"

#include "pointlightcullingpass.hpp"
#include "passes/lighting/pointlightorder.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/scene/camera.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string_view>


namespace render {

namespace {

static_assert(sizeof(PointLightSortConstants) == 4 * sizeof(uint32_t));
static_assert(scene::kMaxPointLights == 1024);

constexpr uint32_t kMinTiledPointLights = 16;

UniqueBuffer createStructuredUploadBuffer(GpuResourceManager& resources, size_t size, uint32_t stride)
{
	IBuffer::Desc desc = {};
	desc.size = size;
	desc.stride = stride;
	desc.usage = EBufferUsage::kStructured | EBufferUsage::kCpuWrite;
	return resources.createUniqueBuffer(desc, EGpuMemoryGroup::kLighting);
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
	sort_desc.shader_state.shader_name = "lighting/direct/point_light_sort";
	sort_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	sort_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(PointLightSortConstants) / sizeof(uint32_t));
	pass->point_light_sort_pipeline_ = pipeline_state_manager.createPipelineState(sort_desc);
	pass->point_light_culling_pass_ = PointLightCullingPass::create(render_device, pipeline_state_manager);
	pass->point_tile_fallback_ = resources.createUniqueBuffer({ sizeof(uint32_t), 0, 0, EBufferUsage::kTypedUint32 | EBufferUsage::kCpuWrite },
		EGpuMemoryGroup::kLighting);
	ASSERT_MSG_RETURN_NULL(pass->point_tile_fallback_, "Failed to allocate fallback point-light masks");
	const uint32_t empty_mask = 0;
	pass->point_tile_fallback_->upload(&empty_mask, sizeof(empty_mask));
	for (uint32_t index = 0; index < kBackBufferCount; ++index)
	{
		UniqueBuffer& lights = pass->point_light_buffers_[index];
		lights = createStructuredUploadBuffer(resources, scene::kMaxPointLights * sizeof(PointLightConstants), sizeof(PointLightConstants));
		ASSERT_MSG_RETURN_NULL(lights, "Failed to allocate deferred point lights");
		SET_RENDER_OBJECT_DEBUG_NAME(*lights, "DirectLighting {}", index);
		UniqueBuffer& order = pass->point_light_index_buffers_[index];
		order = resources.createUniqueBuffer(index_desc, EGpuMemoryGroup::kLighting);
		ASSERT_MSG_RETURN_NULL(order, "Failed to allocate sorted point light indices");
		SET_RENDER_OBJECT_DEBUG_NAME(*order, "PointLightIndices {}", index);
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
}


#ifndef BOREAL_DEPLOY
std::optional<PointLightCullingStats> DirectLighting::getPointLightCullingStats() const
{
	return point_light_culling_pass_ ? point_light_culling_pass_->getStats() : std::nullopt;
}
#endif


uint32_t DirectLighting::updateLights(std::span<const scene::PointLight> scene_lights)
{
	point_lights_.clear();
	uint32_t active_count = 0;
	point_lights_.reserve(scene_lights.size());
	for (uint32_t light_index = 0; light_index < scene_lights.size(); ++light_index)
	{
		const scene::PointLight& point = scene_lights[light_index];
		const bool active = isPointLightActive(point);
		active_count += active ? 1u : 0u;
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
	const PointShadowMaps& shadows, const scene::Camera& camera,
	const RenderPassSettings& passes, ELightingModel lighting_model, bool diffuse_ibl_only)
{
	const uint32_t frame_slot = frame_slot_;
	const FenceValue previous_use = frame_fences_[frame_slot];
	if (previous_use && !render_device_.isDirectQueueComplete(previous_use))
	{
		render_device_.waitForDirectQueue(previous_use);
	}
	used_this_frame_ = true;
	scene_lights = scene_lights.first(std::min<size_t>(scene_lights.size(), scene::kMaxPointLights));
	const uint32_t active_count = updateLights(scene_lights);
	const uint32_t count = diffuse_ibl_only ? 0u : active_count;
	const bool sort = passes.geometry.gpu_sorting && point_light_sort_pipeline_ && count > 1;
	if (!sort && count) uploadOrder(scene_lights, camera.getPosition());
#ifndef BOREAL_DEPLOY
	point_light_tile_masks_ = nullptr;
	point_light_culling_status_ = !passes.direct.tiled_point_lights ? ERenderPassStatus::kDisabled :
		diffuse_ibl_only ? ERenderPassStatus::kDebugView :
		count < kMinTiledPointLights ? ERenderPassStatus::kTooFewLights : ERenderPassStatus::kGpuFallback;
	point_light_sort_status_ = !passes.geometry.gpu_sorting ? ERenderPassStatus::kDisabled :
		count > 1 ? ERenderPassStatus::kGpuFallback : ERenderPassStatus::kNothingToSort;
	if (point_light_culling_pass_ && (!passes.direct.tiled_point_lights || count < kMinTiledPointLights))
		point_light_culling_pass_->resetStats();
#endif
	DirectLightingBindings bindings{ *point_light_buffers_[point_light_slot_], point_light_index_buffers_[frame_slot].get(),
		point_tile_fallback_.get(), count, 0, shadows };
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
	return bindings;
}


void DirectLightingBindings::bindPointShadows(std::span<const scene::PointLight> lights_in_scene, const ShadowSettings& settings)
{
	lights_in_scene = lights_in_scene.first(std::min<size_t>(lights_in_scene.size(), scene::kMaxPointLights));
	for (uint32_t light_index = 0; light_index < lights_in_scene.size(); ++light_index)
	{
		const auto& point = lights_in_scene[light_index];
		if (point.casts_shadows)
		{
			const auto shadow = std::find_if(shadows.begin(), shadows.end(),
				[&point](const PointShadowMap& map) { return map.light == &point; });
			if (shadow != shadows.end())
			{
				const uint32_t slot = static_cast<uint32_t>(shadow - shadows.begin());
				const uint32_t shift = pointShadowSlotShift(light_index);
				const uint32_t packed_slot = slot + 1;
				slots[light_index / kPointShadowSlotsPerWord] |= packed_slot << shift;
			}
		}
	}
	for (uint32_t index = 0; index < scene::kMaxPointShadowMaps; ++index)
	{
		const PointShadowMap& shadow = shadows[index];
		near_planes[index] = shadow.near_plane;
		if (settings.point_filtering && settings.point_pcss && shadow.light && std::isfinite(shadow.light->source_radius))
		{
			source_radii[index] = std::clamp(shadow.light->source_radius, 0.0f, shadow.light->radius);
		}
	}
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


void DirectLighting::uploadOrder(std::span<const scene::PointLight> lights, const math::Vector3& eye)
{
	buildPointLightOrder(lights, eye, fallback_point_light_order_);
	point_light_index_buffers_[frame_slot_]->upload(fallback_point_light_order_.data(), fallback_point_light_order_.size() * sizeof(uint32_t));
}


bool DirectLighting::addPasses(FrameGraph& targets, std::optional<DirectLightingBindings>& bindings, const scene::Camera& camera,
	std::span<const scene::PointLight> lights, const RenderPassSettings& passes, bool diffuse_ibl_only)
{
	if (diffuse_ibl_only) return true;
	lights = lights.first(std::min<size_t>(lights.size(), scene::kMaxPointLights));
	const auto count = static_cast<uint32_t>(std::count_if(lights.begin(), lights.end(), isPointLightActive));
	auto& graph = targets.graph;
	const bool tiled = passes.direct.tiled_point_lights && point_light_culling_pass_ && count >= kMinTiledPointLights;
	char mode[8]{};
	size_t length = 0;
	const bool async = tiled && !targets.point_shadows.empty() &&
		getenv_s(&length, mode, sizeof(mode), "BOREAL_ASYNC_POINT_LIGHTS") == 0 && std::string_view(mode) == "1";
	const auto read_lights = [&](RenderGraphBuilder& builder)
	{
		builder.read(targets.lights);
		if (!async) return;
		builder.setQueue(ECommandListType::kCompute);
		builder.allowParallelRecording();
		builder.overlapWithWriter(targets.point_shadows.front());
	};
	if (passes.geometry.gpu_sorting && point_light_sort_pipeline_ && count > 1)
	{
		const auto indices = graph.createBuffer("GpuPointLightIndices", { point_light_index_buffers_[frame_slot_]->getDesc().size,
			0, 0, EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess }, EGpuMemoryGroup::kLighting);
		targets.point_order = indices;
		if (!graph.addPass("Point light sort", [&](RenderGraphBuilder& builder)
		{
			read_lights(builder);
			builder.singleDispatch();
			builder.write(indices, EResourceState::kUnorderedAccess);
		}, [this, &bindings, &camera, lights, indices](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			auto& output = context.getBuffer(indices);
			commands.setPipelineState(*point_light_sort_pipeline_);
			commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&bindings->lights), DescriptorResource::bufferUAV(&output) });
			if (commands.hasDescriptorBindingFailure())
			{
				uploadOrder(lights, camera.getPosition());
				return;
			}
			PROFILE_GPU(commands, "Sort point lights by distance");
			const PointLightSortConstants constants{ camera.getPosition(), static_cast<uint32_t>(lights.size()) };
			commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
			commands.dispatch(1, 1, 1);
			bindings->indices = &output;
#ifndef BOREAL_DEPLOY
			point_light_sort_status_ = ERenderPassStatus::kScheduled;
#endif
		})) return false;
	}

	if (!tiled) return true;
	const auto& size = graph.getTexture(targets.depth)->desc;
	const auto masks = graph.createBuffer("PointLightTileMasks", PointLightCullingPass::maskDesc(count, size.width, size.height),
		EGpuMemoryGroup::kLighting);
	targets.point_masks = masks;
	return graph.addPass("Point light culling", [&](RenderGraphBuilder& builder)
	{
		read_lights(builder);
		if (targets.point_order) builder.read(*targets.point_order, EResourceState::kShaderResource);
		builder.write(masks, EResourceState::kUnorderedAccess);
	}, [this, &bindings, &camera, masks, size](RenderGraphContext& context)
	{
		const auto result = point_light_culling_pass_->record(context.commands, context.getBuffer(masks), camera,
			bindings->lights, *bindings->indices, bindings->count, size.width, size.height, frame_slot_);
		if (result.masks)
		{
			bindings->masks = result.masks;
			bindings->tile_columns = result.columns;
#ifndef BOREAL_DEPLOY
			point_light_tile_masks_ = result.masks;
			point_light_culling_status_ = ERenderPassStatus::kScheduled;
#endif
		}
#ifndef BOREAL_DEPLOY
		else point_light_culling_pass_->resetStats();
#endif
	});
}

}  // namespace render
