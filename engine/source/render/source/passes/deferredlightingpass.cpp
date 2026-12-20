#include "deferredlightingpass.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "gi/diffuseskybrixelizer.hpp"
#include "gi/diffuseskyradeonrays.hpp"
#include "gi/radeonraysscene.hpp"
#include "pointlightcullingpass.hpp"
#include "pointlightorder.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/debug/gpuprofiler.h>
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
constexpr uint32_t kLightingBufferCount = 3;
constexpr uint32_t kSkyIrradianceRegister = kLightingTextureCount + kLightingBufferCount + scene::kMaxPointShadowMaps;
constexpr uint32_t kPointShadowSlotsPerWord = 4;
constexpr uint32_t kPointShadowSlotBits = 8;
constexpr uint32_t kPointShadowSlotWords = scene::kMaxPointLights / kPointShadowSlotsPerWord;
constexpr uint32_t kPointShadowRsmFlag = 1u << (kPointShadowSlotBits - 1);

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
	float point_shadow_source_radii[scene::kMaxPointShadowMaps];
};

struct PointLightSortConstants
{
	math::Vector3 eye;
	uint32_t count;
};
static_assert(sizeof(PointLightSortConstants) == 4 * sizeof(uint32_t));
static_assert(scene::kMaxPointLights == 1024);

constexpr uint32_t kMinTiledPointLights = 16;
constexpr uint32_t kSpecularAntiAliasing = 1u;
constexpr uint32_t kIsolateLighting = 2u;
constexpr uint32_t kUnfilteredPointShadows = 4u;
constexpr uint32_t kDiffuseSkyIrradiance = 16u;
constexpr uint32_t kPointShadowStrengthShift = 8;
static_assert(kMaxPointShadowStrengthPercent <= 0xff);

constexpr size_t kConstantBufferAlignment = 256;
constexpr size_t kLightingBufferSize = (sizeof(LightingConstants) + kConstantBufferAlignment - 1) & ~(kConstantBufferAlignment - 1);
static_assert(sizeof(PointLightConstants) == 32);
static_assert(offsetof(LightingConstants, point_shadow_near_planes) == 112);
static_assert(offsetof(LightingConstants, point_shadow_slots) == 112 + scene::kMaxPointShadowMaps * sizeof(float));
static_assert(offsetof(LightingConstants, point_shadow_source_radii) ==
	offsetof(LightingConstants, point_shadow_slots) + kPointShadowSlotWords * sizeof(uint32_t) + 16);
static_assert(kPointShadowSlotWords % 4 == 0 && scene::kMaxPointLights % kPointShadowSlotsPerWord == 0);
static_assert(scene::kMaxPointShadowMaps % 4 == 0 && scene::kMaxPointShadowMaps < kPointShadowRsmFlag);

IBuffer* createStructuredUploadBuffer(GpuResourceManager& resources, size_t size, uint32_t stride)
{
	IBuffer::Desc desc = {};
	desc.size = size;
	desc.stride = stride;
	desc.usage = EBufferUsage::kStructured | EBufferUsage::kCpuWrite;
	return resources.createBuffer(desc);
}

}  // namespace


std::unique_ptr<DeferredLightingPass> DeferredLightingPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc lighting_desc = {};
	lighting_desc.shader_state.shader_name = "deferred_lighting";
	lighting_desc.shader_state.addDefine(L"POINT_SHADOW_MAP_COUNT", std::to_wstring(scene::kMaxPointShadowMaps));
	lighting_desc.shader_state.addDefine(L"POINT_SHADOW_SLOT_VECTORS", std::to_wstring(kPointShadowSlotWords / 4));
	lighting_desc.shader_state.addDefine(L"SKY_IRRADIANCE_REGISTER", L"t" + std::to_wstring(kSkyIrradianceRegister));
	lighting_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, kSkyIrradianceRegister + 1 },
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

	ssgi_desc.shader_state.addDefine(L"SSGI_RSM_SOURCE", L"1");
	ssgi_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	IPipelineState* hybrid_pipeline_state = pipeline_state_manager.createPipelineState(ssgi_desc);
	lighting_desc.shader_state.addDefine(L"SSGI_RSM_SOURCE", L"1");
	lighting_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	IPipelineState* reflection_hybrid_pipeline_state = pipeline_state_manager.createPipelineState(lighting_desc);
	ASSERT_MSG_RETURN_NULL(hybrid_pipeline_state && reflection_hybrid_pipeline_state, "Failed to create the deferred hybrid lighting pipelines");

	std::unique_ptr<DeferredLightingPass> pass(new DeferredLightingPass(render_device,
		{ *pipeline_state, *ssgi_pipeline_state, *reflection_pipeline_state, *reflection_ssgi_pipeline_state,
			*hybrid_pipeline_state, *reflection_hybrid_pipeline_state }));
	IBuffer::Desc buffer_desc = {};
	buffer_desc.size = kLightingBufferSize;
	buffer_desc.usage = EBufferUsage::kConstant;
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
		IBuffer*& buffer = pass->lighting_buffers_[index];
		buffer = resources.createBuffer(buffer_desc);
		ASSERT_MSG_RETURN_NULL(buffer, "Failed to allocate deferred lighting constants");
		SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "DeferredLightingConstants");
		IBuffer*& lights = pass->point_light_buffers_[index];
		lights = createStructuredUploadBuffer(resources, scene::kMaxPointLights * sizeof(PointLightConstants), sizeof(PointLightConstants));
		ASSERT_MSG_RETURN_NULL(lights, "Failed to allocate deferred point lights");
		SET_RENDER_OBJECT_DEBUG_NAME(*lights, "DeferredPointLights {}", index);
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


#ifndef BOREAL_DEPLOY
std::optional<PointLightCullingStats> DeferredLightingPass::getPointLightCullingStats() const
{
	return point_light_culling_pass_ ? point_light_culling_pass_->getStats() : std::nullopt;
}
#endif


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
	if (rsm_source_lighting_)
	{
		allocateRsmSourceLighting(width, height, targets);
	}
}


void DeferredLightingPass::allocateRsmSourceLighting(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneLightingFormat;
	desc.render_target = true;
	targets.allocate(rsm_source_lighting_, desc, "SsgiRsmSourceLighting");
}


DiffuseSkyResult DeferredLightingPass::traceDiffuseSky(const scene::Camera& camera, ITexture& depth, const ITexture& normal,
	const ITexture& geometric_normal, const ITexture& radiance, std::span<const StaticMeshDraw> draws,
	uint64_t geometry_version, uint64_t mesh_snapshot, const ITexture& motion, const MeshMotionFrame& motion_frame,
	const RenderPassSettings& passes, RadeonRaysScene* ray_scene, bool share_primary, bool screen_trace, const ITexture* depth_pyramid,
	const PairedPrimaryRays& paired)
{
	const uint32_t width = depth.getWidth();
	const uint32_t height = depth.getHeight();
	const bool use_brixelizer = passes.diffuse_ibl_sky_method == EDiffuseSkyVisibilityMethod::kBrixelizer;
	if (!sky_irradiance_ || sky_irradiance_->getWidth() != width || sky_irradiance_->getHeight() != height)
	{
		FrameTargetResize targets(render_device_.getResourceManager());
		ITexture::Desc desc = {};
		desc.width = width;
		desc.height = height;
		desc.format = ETextureFormat::kRGBA32_Float;
		desc.unordered_access = true;
		targets.allocate(sky_irradiance_, desc, "DiffuseSkyIrradiance");
		const FenceValue last_use = *std::max_element(lighting_fences_.begin(), lighting_fences_.end());
		if (sky_irradiance_ && last_use != 0 && !render_device_.isDirectQueueComplete(last_use))
		{
			render_device_.waitForDirectQueue(last_use);
		}
		if (!targets.apply())
		{
			return {};
		}
	}

	if (use_brixelizer)
	{
		const uint32_t ray_count = std::clamp(passes.diffuse_ibl_sky_rays_per_pixel, 1u, kMaxBrixelizerSkyRayCount);
		if (!sky_brixelizer_initialized_)
		{
			sky_brixelizer_ = DiffuseSkyBrixelizer::create(render_device_);
			sky_brixelizer_initialized_ = true;
		}
		const math::Matrix4x4 inverse_view_projection = camera.buildInverseViewProjection(camera.getPosition());
		const float distance = std::clamp(passes.diffuse_ibl_sky_trace_distance, 1.0f, kMaxBrixelizerSkyDistance);
		const bool traced = sky_brixelizer_ && sky_brixelizer_->execute(draws, geometry_version, inverse_view_projection,
			camera.getPosition(), depth, normal, geometric_normal, radiance, *sky_irradiance_, ray_count, distance);
		if (!traced && !sky_brixelizer_fallback_reported_)
		{
			LOG_WARNING("Diffuse IBL", "Brixelizer sky visibility is unavailable for this frame. Using unoccluded sky irradiance.");
		}
		sky_brixelizer_fallback_reported_ = !traced;
		return { traced ? sky_irradiance_ : nullptr };
	}

	if (ray_scene && !sky_radeon_rays_initialized_)
	{
		sky_radeon_rays_ = DiffuseSkyRadeonRays::create(render_device_, ray_scene->tracer());
		sky_radeon_rays_initialized_ = true;
	}
	const ITexture* traced = nullptr;
	SharedPrimaryRays primary;
	if (sky_radeon_rays_ && ray_scene && ray_scene->prepare(draws, geometry_version, passes.ray_tracing_geometry_lod, nullptr, mesh_snapshot))
	{
		traced = sky_radeon_rays_->execute(ray_scene->geometry(), camera, depth, normal,
			geometric_normal, radiance, *sky_irradiance_, motion, motion_frame, passes, share_primary, screen_trace, depth_pyramid,
			paired, primary);
	}
	if (!traced && !sky_radeon_rays_fallback_reported_)
	{
		LOG_WARNING("Diffuse IBL", "Radeon Rays sky visibility failed, using unoccluded sky irradiance.");
	}
	sky_radeon_rays_fallback_reported_ = !traced;
	return { traced, traced ? primary : SharedPrimaryRays{} };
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
	const uint32_t sky_flag = inputs.diffuse_sky.texture ? kDiffuseSkyIrradiance : 0u;
	constants.flags = (passes.specular_anti_aliasing ? kSpecularAntiAliasing : 0u) | ((direct_only || diffuse_ibl_only) ? kIsolateLighting : 0u) |
		(passes.point_shadow_filtering ? 0u : kUnfilteredPointShadows) | sky_flag | (shadow_strength << kPointShadowStrengthShift);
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
	constants.diffuse_ibl_intensity = !direct_only && (inputs.diffuse_irradiance || inputs.diffuse_sky.texture)
		? scene.getDiffuseIblIntensity() : 0.0f;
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
		const PointShadowMap& shadow = inputs.point_shadow_maps[index];
		constants.point_shadow_near_planes[index] = shadow.near_plane;
		if (passes.point_shadow_filtering && passes.point_shadow_pcss && shadow.light && std::isfinite(shadow.light->source_radius))
		{
			constants.point_shadow_source_radii[index] = std::clamp(shadow.light->source_radius, 0.0f, shadow.light->radius);
		}
	}
	point_lights_.clear();
	const std::vector<scene::PointLight>& scene_lights = scene.getPointLights();
	const size_t scene_light_count = std::min<size_t>(scene_lights.size(), scene::kMaxPointLights);
	point_lights_.reserve(scene_light_count);
	for (uint32_t light_index = 0; light_index < scene_light_count; ++light_index)
	{
		const scene::PointLight& point = scene_lights[light_index];
		const bool active = isPointLightActive(point);
		constants.point_light_count += active && !diffuse_ibl_only ? 1u : 0u;
		if (point.casts_shadows)
		{
			const auto shadow = std::find_if(inputs.point_shadow_maps.begin(), inputs.point_shadow_maps.end(),
				[&point](const PointShadowMap& map) { return map.light == &point; });
			if (shadow != inputs.point_shadow_maps.end())
			{
				const uint32_t slot = static_cast<uint32_t>(shadow - inputs.point_shadow_maps.begin());
				const uint32_t shift = (light_index % kPointShadowSlotsPerWord) * kPointShadowSlotBits;
				// Zero means no shadow map. The high bit marks the lights captured for RSM this frame.
				uint32_t packed_slot = slot + 1;
				if (std::find(inputs.rsm_light_indices.begin(), inputs.rsm_light_indices.end(), light_index) != inputs.rsm_light_indices.end())
				{
					packed_slot |= kPointShadowRsmFlag;
				}
				constants.point_shadow_slots[light_index / kPointShadowSlotsPerWord] |= packed_slot << shift;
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
	const FenceValue previous_use = lighting_fences_[lighting_slot_];
	if (previous_use != 0 && !render_device_.isDirectQueueComplete(previous_use))
	{
		render_device_.waitForDirectQueue(previous_use);
	}
	IBuffer& lighting_buffer = *lighting_buffers_[lighting_slot_];
	const IBuffer& point_light_buffer = *point_light_buffers_[point_light_slot_];
	const IBuffer& point_light_index_buffer = sortPointLights(point_light_buffer, camera_position,
		std::span(scene_lights).first(scene_light_count), constants.point_light_count, passes.gpu_sorting);
	const IBuffer* point_tile_buffer = point_tile_fallback_;
	if (passes.tiled_point_lights && point_light_culling_pass_ && constants.point_light_count >= kMinTiledPointLights)
	{
		const PointLightCullingOutput culling = point_light_culling_pass_->execute(camera, point_light_buffer, point_light_index_buffer,
			constants.point_light_count, lighting_target.getWidth(), lighting_target.getHeight(), lighting_slot_);
		if (culling.masks)
		{
			point_tile_buffer = culling.masks;
			constants.point_tile_columns = culling.columns;
		}
	}
#ifndef BOREAL_DEPLOY
	point_light_tile_masks_ = constants.point_tile_columns != 0 ? point_tile_buffer : nullptr;
	point_light_culling_status_ = ERenderPassStatus::kDisabled;
	if (passes.tiled_point_lights)
	{
		point_light_culling_status_ = ERenderPassStatus::kScheduled;
		if (diffuse_ibl_only)
		{
			point_light_culling_status_ = ERenderPassStatus::kDebugView;
		}
		else if (constants.point_light_count < kMinTiledPointLights)
		{
			point_light_culling_status_ = ERenderPassStatus::kTooFewLights;
		}
		else if (constants.point_tile_columns == 0)
		{
			point_light_culling_status_ = ERenderPassStatus::kGpuFallback;
		}
	}
	point_light_sort_status_ = !passes.gpu_sorting ? ERenderPassStatus::kDisabled : ERenderPassStatus::kNothingToSort;
	if (passes.gpu_sorting && constants.point_light_count > 1)
	{
		point_light_sort_status_ = &point_light_index_buffer == gpu_point_light_index_buffers_[lighting_slot_]
			? ERenderPassStatus::kScheduled : ERenderPassStatus::kGpuFallback;
	}
	if (point_light_culling_pass_ && constants.point_tile_columns == 0)
	{
		point_light_culling_pass_->resetStats();
	}
#endif
	lighting_buffer.upload(&constants, sizeof(constants));

	ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "DeferredLighting");
	command_list.transitionTexture(inputs.depth, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	command_list.transitionTexture(lighting_target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	if (output_ssgi_source)
	{
		command_list.transitionTexture(*ssgi_source_lighting_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	}
	const bool output_rsm_source = output_ssgi_source && !inputs.rsm_light_indices.empty();
	if (output_rsm_source)
	{
		command_list.transitionTexture(*rsm_source_lighting_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	}
	if (output_specular)
	{
		command_list.transitionTexture(*specular_ibl_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		command_list.transitionTexture(*specular_response_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		if (output_rsm_source)
		{
			command_list.setRenderTargets({ &lighting_target, specular_ibl_, specular_response_, ssgi_source_lighting_, rsm_source_lighting_ });
			command_list.setPipelineState(pipelines_.reflection_hybrid);
		}
		else if (output_ssgi_source)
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
	else if (output_rsm_source)
	{
		command_list.setRenderTargets({ &lighting_target, ssgi_source_lighting_, rsm_source_lighting_ });
		command_list.setPipelineState(pipelines_.lighting_hybrid);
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
	std::array<DescriptorResource, kSkyIrradianceRegister + 2> descriptors = {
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
		DescriptorResource::bufferSRV(&point_light_index_buffer),
	};
	for (uint32_t slot = 0; slot < scene::kMaxPointShadowMaps; ++slot)
	{
		const ITexture* texture = inputs.point_shadow_maps[slot].texture;
		descriptors[kLightingTextureCount + kLightingBufferCount + slot] =
			DescriptorResource::textureSRV(texture ? texture : &inputs.black_cube_fallback);
	}
	descriptors[kSkyIrradianceRegister] =
		DescriptorResource::textureSRV(inputs.diffuse_sky.texture ? inputs.diffuse_sky.texture : &inputs.white_fallback);
	descriptors.back() = DescriptorResource::bufferCBV(&lighting_buffer);
	command_list.setDescriptorSet(0, descriptors);
	command_list.draw(3, 0);
	if (output_rsm_source)
	{
		command_list.transitionTexture(*rsm_source_lighting_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	}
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
	if (sky_radeon_rays_)
	{
		sky_radeon_rays_->recordSubmission(fence);
	}
	if (sky_brixelizer_)
	{
		sky_brixelizer_->recordSubmission(fence);
	}
#ifndef BOREAL_DEPLOY
	if (point_light_culling_pass_)
	{
		point_light_culling_pass_->recordStatsSubmission(lighting_slot_, fence);
	}
#endif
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
	if (point_tile_fallback_)
	{
		resources.releaseBuffer(*point_tile_fallback_);
	}
	if (sky_irradiance_)
	{
		resources.releaseTexture(*sky_irradiance_);
	}
	for (uint32_t index = 0; index < kBackBufferCount; ++index)
	{
		const std::array buffers = { lighting_buffers_[index], point_light_buffers_[index], point_light_index_buffers_[index],
			gpu_point_light_index_buffers_[index] };
		for (IBuffer* buffer : buffers)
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


const IBuffer& DeferredLightingPass::sortPointLights(const IBuffer& lights, const math::Vector3& eye,
	std::span<const scene::PointLight> scene_lights, uint32_t count, bool use_gpu)
{
	if (use_gpu && gpu_point_light_index_buffers_[lighting_slot_] && count > 1)
	{
		IBuffer& output = *gpu_point_light_index_buffers_[lighting_slot_];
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

	IBuffer& output = *point_light_index_buffers_[lighting_slot_];
	if (count != 0)
	{
		buildPointLightOrder(scene_lights, eye, fallback_point_light_order_);
		output.upload(fallback_point_light_order_.data(), fallback_point_light_order_.size() * sizeof(uint32_t));
	}
	return output;
}

}  // namespace render
