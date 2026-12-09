#include "deferredlightingpass.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <span>


namespace render {

struct PointLightConstants
{
	float position[3];
	float radius;
	float light_gain[3];
	uint32_t casts_shadows;
};

namespace {

constexpr uint32_t kLightingTextureCount = 12;
constexpr uint32_t kLightingBufferCount = 2;
constexpr uint32_t kPointShadowSlotsPerWord = 4;
constexpr uint32_t kPointShadowSlotBits = 8;
constexpr uint32_t kPointShadowSlotWords = scene::kMaxPointLights / kPointShadowSlotsPerWord;

struct DirectionalLightConstants
{
	float direction_to_light[3];
	ELightingModel lighting_model;
	float light_gain[3];
	uint32_t has_directional_light;
};

struct LightingConstants
{
	DirectionalLightConstants directional;
	math::Matrix4x4 inverse_view_projection;
	uint32_t point_light_count;
	float camera_position[3];
	float point_shadow_near_planes[scene::kMaxPointShadowMaps];
	uint32_t point_shadow_slots[kPointShadowSlotWords];
	float diffuse_ibl_intensity;
	uint32_t specular_mip_count;
	uint32_t flags;
	uint32_t point_tile_columns;
};

constexpr uint32_t kPointLightTileSize = 32;
constexpr uint32_t kPointLightMaskBits = 32;
constexpr uint32_t kMinTiledPointLights = 16;
constexpr uint32_t kSpecularAntiAliasing = 1u;
constexpr uint32_t kIsolateLighting = 2u;
constexpr uint32_t kPointShadowStrengthShift = 8;
static_assert(kMaxPointShadowStrengthPercent <= 0xff);

constexpr size_t kConstantBufferAlignment = 256;
constexpr size_t kLightingBufferSize = (sizeof(LightingConstants) + kConstantBufferAlignment - 1) & ~(kConstantBufferAlignment - 1);
static_assert(sizeof(PointLightConstants) == 32);
static_assert(offsetof(LightingConstants, point_shadow_near_planes) == 112);
static_assert(offsetof(LightingConstants, point_shadow_slots) == 112 + scene::kMaxPointShadowMaps * sizeof(float));
static_assert(kPointShadowSlotWords % 4 == 0 && scene::kMaxPointLights % kPointShadowSlotsPerWord == 0);
static_assert(scene::kMaxPointShadowMaps % 4 == 0 && scene::kMaxPointShadowMaps < (1u << kPointShadowSlotBits));

IBuffer* createStructuredUploadBuffer(GpuResourceManager& resources, size_t size, uint32_t stride)
{
	IBuffer::Desc desc = {};
	desc.size = size;
	desc.stride = stride;
	desc.usage = EBufferUsage::kStructured | EBufferUsage::kCpuWrite;
	return resources.createBuffer(desc);
}

void buildPointLightTileMasks(std::span<const PointLightConstants> lights, const scene::Camera& camera, uint32_t width, uint32_t height,
	uint32_t columns, std::vector<uint32_t>& masks)
{
	PROFILE_CPU("Point light tile masks");
	const uint32_t rows = (height + kPointLightTileSize - 1) / kPointLightTileSize;
	const uint32_t words = (static_cast<uint32_t>(lights.size()) + kPointLightMaskBits - 1) / kPointLightMaskBits;
	masks.assign(size_t(columns) * rows * words, 0);
	const math::Matrix4x4& projection = camera.getProjectionMatrix();
	const math::Matrix4x4& view = camera.getViewMatrix();
	const math::Vector3& eye = camera.getPosition();
	const auto project_bounds = [](float center, float radius, float near_z, float far_z, float scale, float offset)
	{
		const float low = center - radius;
		const float high = center + radius;
		const float first = std::min(low / near_z, low / far_z) * scale + offset;
		const float last = std::max(high / near_z, high / far_z) * scale + offset;
		return math::Vector2{ first, last };
	};
	const auto to_tile = [](float uv, uint32_t extent, uint32_t tiles, float padding)
	{
		const float pixel = std::clamp(uv * static_cast<float>(extent) + padding, 0.0f, static_cast<float>(extent));
		return std::min(static_cast<uint32_t>(pixel) / kPointLightTileSize, tiles - 1);
	};
	for (uint32_t index = 0; index < lights.size(); ++index)
	{
		const PointLightConstants& light = lights[index];
		const math::Vector4 center = view * math::Vector4(light.position[0] - eye.x, light.position[1] - eye.y, light.position[2] - eye.z, 0.0f);
		const float far_z = center.z + light.radius;
		const float near_z = std::max(camera.getNearPlane(), center.z - light.radius);
		if (far_z < near_z || near_z > camera.getFarPlane())
		{
			continue;
		}
		// Project a conservative box clipped to the near plane with the same jitter as the G-buffer.
		const math::Vector2 x = project_bounds(center.x, light.radius, near_z, far_z, projection.m00, projection.m02);
		const math::Vector2 y = project_bounds(center.y, light.radius, near_z, far_z, projection.m11, projection.m12);
		if (x.y < -1.0f || x.x > 1.0f || y.y < -1.0f || y.x > 1.0f)
		{
			continue;
		}
		const uint32_t left = to_tile(0.5f + 0.5f * x.x, width, columns, -1.0f);
		const uint32_t right = to_tile(0.5f + 0.5f * x.y, width, columns, 1.0f);
		const uint32_t top = to_tile(0.5f - 0.5f * y.y, height, rows, -1.0f);
		const uint32_t bottom = to_tile(0.5f - 0.5f * y.x, height, rows, 1.0f);
		const uint32_t word = index / kPointLightMaskBits;
		const uint32_t bit = 1u << (index % kPointLightMaskBits);
		for (uint32_t row = top; row <= bottom; ++row)
		{
			for (uint32_t column = left; column <= right; ++column)
			{
				masks[(size_t(row) * columns + column) * words + word] |= bit;
			}
		}
	}
}

}  // namespace


std::unique_ptr<DeferredLightingPass> DeferredLightingPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc lighting_desc = {};
	lighting_desc.shader_state.shader_name = "deferred_lighting";
	lighting_desc.shader_state.addDefine(L"POINT_SHADOW_MAP_COUNT", std::to_wstring(scene::kMaxPointShadowMaps));
	lighting_desc.shader_state.addDefine(L"POINT_SHADOW_SLOT_VECTORS", std::to_wstring(kPointShadowSlotWords / 4));
	lighting_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, kLightingTextureCount + kLightingBufferCount + scene::kMaxPointShadowMaps },
		DescriptorRange{ DescriptorType::kCBV, 0, 1 } });
	lighting_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	lighting_desc.output_merger_state.depth_stencil.depth_enable = false;
	lighting_desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(lighting_desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to create the deferred lighting pipeline");

	GraphicsPipelineDesc ssgi_desc = lighting_desc;
	ssgi_desc.shader_state.addDefine(L"SSGI_SOURCE", L"1");
	ssgi_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	IPipelineState* ssgi_pipeline_state = pipeline_state_manager.createPipelineState(ssgi_desc);
	ASSERT_MSG_RETURN_NULL(ssgi_pipeline_state, "Failed to create the deferred lighting SSGI pipeline");

	lighting_desc.shader_state.addDefine(L"SSR_COMPOSITION", L"1");
	lighting_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	lighting_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	IPipelineState* reflection_pipeline_state = pipeline_state_manager.createPipelineState(lighting_desc);
	ASSERT_MSG_RETURN_NULL(reflection_pipeline_state, "Failed to create the deferred lighting reflection pipeline");

	lighting_desc.shader_state.addDefine(L"SSGI_SOURCE", L"1");
	lighting_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	IPipelineState* reflection_ssgi_pipeline_state = pipeline_state_manager.createPipelineState(lighting_desc);
	ASSERT_MSG_RETURN_NULL(reflection_ssgi_pipeline_state, "Failed to create the deferred lighting reflection and SSGI pipeline");

	std::unique_ptr<DeferredLightingPass> pass(new DeferredLightingPass(render_device,
		{ *pipeline_state, *ssgi_pipeline_state, *reflection_pipeline_state, *reflection_ssgi_pipeline_state }));
	IBuffer::Desc buffer_desc = {};
	buffer_desc.size = kLightingBufferSize;
	buffer_desc.usage = EBufferUsage::kConstant;
	GpuResourceManager& resources = render_device.getResourceManager();
	for (uint32_t index = 0; index < kBackBufferCount; ++index)
	{
		IBuffer*& buffer = pass->lighting_buffers_[index];
		buffer = resources.createBuffer(buffer_desc);
		ASSERT_MSG_RETURN_NULL(buffer, "Failed to allocate deferred lighting constants");
		SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "DeferredLightingConstants");
		IBuffer*& lights = pass->point_light_buffers_[index];
		lights = createStructuredUploadBuffer(resources, scene::kMaxPointLights * sizeof(PointLightConstants), sizeof(PointLightConstants));
		ASSERT_MSG_RETURN_NULL(lights, "Failed to allocate deferred point lights");
		SET_RENDER_OBJECT_DEBUG_NAME(*lights, "DeferredPointLights {}", index);
		IBuffer*& tiles = pass->point_tile_buffers_[index];
		tiles = createStructuredUploadBuffer(resources, sizeof(uint32_t), sizeof(uint32_t));
		ASSERT_MSG_RETURN_NULL(tiles, "Failed to allocate point light tile buffer");
		SET_RENDER_OBJECT_DEBUG_NAME(*tiles, "PointLightTileMasks");
	}
	return pass;
}


void DeferredLightingPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneLightingFormat;
	desc.render_target = true;
	targets.allocate(specular_ibl_, desc, "SsrSpecularIbl");
	targets.allocate(specular_response_, desc, "SsrSpecularResponse");
	targets.allocate(ssgi_source_lighting_, desc, "SsgiSourceLighting");
}


void DeferredLightingPass::execute(const scene::Scene& scene, const scene::Camera& camera, ELightingModel lighting_model,
	const DeferredLightingInputs& inputs, ITexture& lighting_target, const RenderPassSettings& passes, bool output_specular,
	bool output_ssgi_source, EDebugRenderView debug_view)
{
	const scene::DirectionalLight& light = scene.getDirectionalLight();
	LightingConstants constants = {};
	constants.directional.lighting_model = lighting_model;
	const bool direct_only = debug_view == EDebugRenderView::kDirectOnly;
	const bool diffuse_ibl_only = debug_view == EDebugRenderView::kDiffuseIblOnly;
	const uint32_t shadow_strength = std::min(passes.point_shadow_strength_percent, kMaxPointShadowStrengthPercent);
	constants.flags = (passes.specular_anti_aliasing ? kSpecularAntiAliasing : 0u) | ((direct_only || diffuse_ibl_only) ? kIsolateLighting : 0u) |
		(shadow_strength << kPointShadowStrengthShift);
	if (!diffuse_ibl_only && light.enabled && light.intensity > 0.0f && light.direction_to_light.lengthSq() > 0.0f)
	{
		const math::Vector3 direction = light.direction_to_light.normalize();
		constants.directional = {
			{ direction.x, direction.y, direction.z }, lighting_model,
			{ std::max(light.color.x, 0.0f) * light.intensity,
			  std::max(light.color.y, 0.0f) * light.intensity,
			  std::max(light.color.z, 0.0f) * light.intensity }, 1,
		};
	}

	constants.inverse_view_projection = camera.buildInverseViewProjection(camera.getPosition());
	constants.diffuse_ibl_intensity = !direct_only && inputs.diffuse_irradiance ? scene.getDiffuseIblIntensity() : 0.0f;
	if (!direct_only && !diffuse_ibl_only && inputs.specular_radiance && inputs.specular_brdf_lut)
	{
		constants.specular_mip_count = inputs.specular_radiance->getDesc().mipCount;
	}
	const math::Vector3& camera_position = camera.getPosition();
	constants.camera_position[0] = camera_position.x;
	constants.camera_position[1] = camera_position.y;
	constants.camera_position[2] = camera_position.z;
	for (uint32_t index = 0; index < scene::kMaxPointShadowMaps; ++index)
	{
		constants.point_shadow_near_planes[index] = inputs.point_shadow_maps[index].near_plane;
	}
	point_lights_.clear();
	point_lights_.reserve(std::min(scene.getPointLights().size(), size_t(scene::kMaxPointLights)));
	for (const scene::PointLight& point : scene.getPointLights())
	{
		if (point_lights_.size() == scene::kMaxPointLights)
		{
			break;
		}
		if (!point.enabled || point.radius <= 0.0f || point.intensity <= 0.0f || !std::isfinite(point.radius) ||
			!std::isfinite(point.position.x) || !std::isfinite(point.position.y) || !std::isfinite(point.position.z))
		{
			continue;
		}

		if (point.casts_shadows)
		{
			const auto shadow = std::find_if(inputs.point_shadow_maps.begin(), inputs.point_shadow_maps.end(),
				[&point](const PointShadowMap& map) { return map.light == &point; });
			if (shadow != inputs.point_shadow_maps.end())
			{
				const uint32_t slot = static_cast<uint32_t>(shadow - inputs.point_shadow_maps.begin());
				const uint32_t light_index = static_cast<uint32_t>(point_lights_.size());
				const uint32_t shift = (light_index % kPointShadowSlotsPerWord) * kPointShadowSlotBits;
				// Zero means the light has no shadow map this frame.
				constants.point_shadow_slots[light_index / kPointShadowSlotsPerWord] |= (slot + 1) << shift;
			}
		}
		point_lights_.push_back({
			{ point.position.x, point.position.y, point.position.z }, point.radius,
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
	constants.point_light_count = diffuse_ibl_only ? 0u : static_cast<uint32_t>(uploaded_point_lights_.size());

	const FenceValue previous_use = lighting_fences_[lighting_slot_];
	if (previous_use != 0 && !render_device_.isDirectQueueComplete(previous_use))
	{
		render_device_.waitForDirectQueue(previous_use);
	}
	IBuffer& lighting_buffer = *lighting_buffers_[lighting_slot_];
	const IBuffer& point_light_buffer = *point_light_buffers_[point_light_slot_];
	IBuffer*& point_tile_buffer = point_tile_buffers_[lighting_slot_];
	if (passes.tiled_point_lights && constants.point_light_count >= kMinTiledPointLights)
	{
		const uint32_t width = lighting_target.getWidth();
		const uint32_t height = lighting_target.getHeight();
		const uint32_t columns = (width + kPointLightTileSize - 1) / kPointLightTileSize;
		buildPointLightTileMasks(uploaded_point_lights_, camera, width, height, columns, point_tile_masks_);
		const size_t bytes = point_tile_masks_.size() * sizeof(uint32_t);
		if (bytes > point_tile_buffer->getDesc().size)
		{
			GpuResourceManager& resources = render_device_.getResourceManager();
			if (IBuffer* replacement = createStructuredUploadBuffer(resources, bytes, sizeof(uint32_t)))
			{
				resources.releaseBuffer(*point_tile_buffer);
				point_tile_buffer = replacement;
				SET_RENDER_OBJECT_DEBUG_NAME(*point_tile_buffer, "PointLightTileMasks");
			}
		}
		if (bytes <= point_tile_buffer->getDesc().size)
		{
			point_tile_buffer->upload(point_tile_masks_.data(), bytes);
			constants.point_tile_columns = columns;
		}
	}
	lighting_buffer.upload(&constants, sizeof(constants));

	ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "DeferredLighting");
	command_list.transitionTexture(inputs.depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	command_list.transitionTexture(lighting_target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	if (output_ssgi_source)
	{
		command_list.transitionTexture(*ssgi_source_lighting_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	}
	if (output_specular)
	{
		command_list.transitionTexture(*specular_ibl_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		command_list.transitionTexture(*specular_response_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		if (output_ssgi_source)
		{
			command_list.setRenderTargets({ &lighting_target, specular_ibl_, specular_response_, ssgi_source_lighting_ });
			command_list.setPipelineState(pipelines_.reflection_ssgi);
		}
		else
		{
			command_list.setRenderTargets({ &lighting_target, specular_ibl_, specular_response_ });
			command_list.setPipelineState(pipelines_.reflection);
		}
	}
	else if (output_ssgi_source)
	{
		command_list.setRenderTargets({ &lighting_target, ssgi_source_lighting_ });
		command_list.setPipelineState(pipelines_.lighting_ssgi);
	}
	else
	{
		command_list.setRenderTarget(lighting_target);
		command_list.setPipelineState(pipelines_.lighting);
	}
	command_list.setFullscreenViewport(lighting_target);
	std::array<DescriptorResource, kLightingTextureCount + kLightingBufferCount + scene::kMaxPointShadowMaps + 1> descriptors = {
		DescriptorResource::textureSRV(&inputs.albedo),
		DescriptorResource::textureSRV(&inputs.world_normal), DescriptorResource::textureSRV(&inputs.depth),
		DescriptorResource::textureSRV(&inputs.material),
		DescriptorResource::textureSRV(inputs.diffuse_irradiance ? inputs.diffuse_irradiance : &inputs.white_fallback),
		DescriptorResource::textureSRV(inputs.specular_radiance ? inputs.specular_radiance : &inputs.black_cube_fallback),
		DescriptorResource::textureSRV(inputs.specular_brdf_lut ? inputs.specular_brdf_lut : &inputs.white_fallback),
		DescriptorResource::textureSRV(&inputs.ambient_occlusion),
		DescriptorResource::textureSRV(&inputs.shadow_visibility),
		DescriptorResource::textureSRV(&inputs.geometric_normal), DescriptorResource::textureSRV(&inputs.emissive),
		DescriptorResource::textureSRV(&inputs.specular),
		DescriptorResource::bufferSRV(&point_light_buffer), DescriptorResource::bufferSRV(point_tile_buffer),
	};
	for (uint32_t slot = 0; slot < scene::kMaxPointShadowMaps; ++slot)
	{
		const ITexture* texture = inputs.point_shadow_maps[slot].texture;
		descriptors[kLightingTextureCount + kLightingBufferCount + slot] =
			DescriptorResource::textureSRV(texture ? texture : &inputs.black_cube_fallback);
	}
	descriptors.back() = DescriptorResource::bufferCBV(&lighting_buffer);
	command_list.setDescriptorSet(0, descriptors);
	command_list.draw(3, 0);
	if (output_specular)
	{
		command_list.transitionTexture(*specular_ibl_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		command_list.transitionTexture(*specular_response_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	}
	if (output_ssgi_source)
	{
		command_list.transitionTexture(*ssgi_source_lighting_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	}
	command_list.transitionTexture(lighting_target, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(inputs.depth, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	render_device_.submitCommandList(command_list);
}


void DeferredLightingPass::recordSubmission(FenceValue fence)
{
	lighting_fences_[lighting_slot_] = fence;
	point_light_fences_[point_light_slot_] = fence;
	lighting_slot_ = (lighting_slot_ + 1) % kBackBufferCount;
}


DeferredLightingPass::~DeferredLightingPass()
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	const FenceValue last_use = std::max(*std::max_element(lighting_fences_.begin(), lighting_fences_.end()),
		*std::max_element(point_light_fences_.begin(), point_light_fences_.end()));
	if (last_use != 0 && !render_device_.isDirectQueueComplete(last_use))
	{
		render_device_.waitForDirectQueue(last_use);
	}
	for (uint32_t index = 0; index < kBackBufferCount; ++index)
	{
		for (IBuffer* buffer : { lighting_buffers_[index], point_light_buffers_[index], point_tile_buffers_[index] })
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
	}
}


DeferredLightingPass::DeferredLightingPass(IRenderDevice& render_device, const PipelineStates& pipelines)
	: render_device_(render_device)
	, pipelines_(pipelines)
{}


}  // namespace render
