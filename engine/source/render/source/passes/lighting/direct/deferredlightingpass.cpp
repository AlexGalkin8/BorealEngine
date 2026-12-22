#include "deferredlightingpass.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "directlighting.hpp"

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
#include <cstddef>


namespace render {

namespace {

constexpr uint32_t kLightingTextureCount = 12;
constexpr uint32_t kLightingBufferCount = 3;
constexpr uint32_t kSkyIrradianceRegister = kLightingTextureCount + kLightingBufferCount + scene::kMaxPointShadowMaps;

struct LightingConstants
{
	DirectionalLightConstants directional;
	math::Matrix4x4 inverse_view_projection;
	uint32_t point_light_count;
	float camera_position[3];
	PointShadowValues point_shadow_near_planes;
	PointShadowSlots point_shadow_slots;
	float diffuse_ibl_intensity;
	uint32_t specular_mip_count;
	uint32_t flags;
	uint32_t point_tile_columns;
	PointShadowValues point_shadow_source_radii;
};

constexpr uint32_t kSpecularAntiAliasing = 1u;
constexpr uint32_t kIsolateLighting = 2u;
constexpr uint32_t kUnfilteredPointShadows = 4u;
constexpr uint32_t kDiffuseSkyIrradiance = 16u;
constexpr uint32_t kPointShadowStrengthShift = 8;
static_assert(kMaxPointShadowStrengthPercent <= 0xff);

constexpr size_t kConstantBufferAlignment = 256;
constexpr size_t kLightingBufferSize = (sizeof(LightingConstants) + kConstantBufferAlignment - 1) & ~(kConstantBufferAlignment - 1);
static_assert(offsetof(LightingConstants, point_shadow_near_planes) == 112);
static_assert(offsetof(LightingConstants, point_shadow_slots) == 112 + scene::kMaxPointShadowMaps * sizeof(float));
static_assert(offsetof(LightingConstants, point_shadow_source_radii) ==
	offsetof(LightingConstants, point_shadow_slots) + kPointShadowSlotWords * sizeof(uint32_t) + 16);
static_assert(kPointShadowSlotWords % 4 == 0 && scene::kMaxPointLights % kPointShadowSlotsPerWord == 0);
static_assert(scene::kMaxPointShadowMaps % 4 == 0 && scene::kMaxPointShadowMaps < (1u << kPointShadowSlotBits));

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

	std::unique_ptr<DeferredLightingPass> pass(new DeferredLightingPass(render_device,
		{ *pipeline_state, *ssgi_pipeline_state, *reflection_pipeline_state, *reflection_ssgi_pipeline_state }));
	IBuffer::Desc buffer_desc = {};
	buffer_desc.size = kLightingBufferSize;
	buffer_desc.usage = EBufferUsage::kConstant;
	GpuResourceManager& resources = render_device.getResourceManager();
	for (uint32_t index = 0; index < kBackBufferCount; ++index)
	{
		auto& buffer = pass->lighting_buffers_[index];
		buffer = resources.createUniqueBuffer(buffer_desc, EGpuMemoryGroup::kLighting);
		ASSERT_MSG_RETURN_NULL(buffer, "Failed to allocate deferred lighting constants");
		SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "DeferredLightingConstants");
	}
	return pass;
}


void DeferredLightingPass::stageReflections(uint32_t width, uint32_t height, FrameTargetResize& targets, bool needed)
{
	// The reflection MRT variant always writes both outputs.
	targets.requireColorTarget(specular_ibl_, needed, width, height, kSceneLightingFormat, "SsrSpecularIbl", EGpuMemoryGroup::kReflections);
	targets.requireColorTarget(specular_response_, needed, width, height, kSceneLightingFormat, "SsrSpecularResponse",
		EGpuMemoryGroup::kReflections);
}


void DeferredLightingPass::stageSsgiSource(uint32_t width, uint32_t height, FrameTargetResize& targets, bool needed)
{
	targets.requireColorTarget(ssgi_source_lighting_, needed, width, height, kSceneLightingFormat, "SsgiSourceLighting", EGpuMemoryGroup::kGI);
}


void DeferredLightingPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	stageReflections(width, height, targets, specular_ibl_ != nullptr);
	stageSsgiSource(width, height, targets, ssgi_source_lighting_ != nullptr);
}


void DeferredLightingPass::prepareTargets(const ITexture& lighting, bool reflections, bool ssgi)
{
	// Independent batches let one path keep working if the other allocation fails.
	if (reflections != (specular_ibl_ != nullptr))
	{
		FrameTargetResize targets(render_device_.getResourceManager());
		stageReflections(lighting.getWidth(), lighting.getHeight(), targets, reflections);
		if (!targets.apply())
		{
			LOG_WARNING("DeferredLighting", "Failed to allocate reflection inputs. Skipping reflections.");
		}
	}
	if (ssgi != (ssgi_source_lighting_ != nullptr))
	{
		FrameTargetResize targets(render_device_.getResourceManager());
		stageSsgiSource(lighting.getWidth(), lighting.getHeight(), targets, ssgi);
		if (!targets.apply())
		{
			LOG_WARNING("DeferredLighting", "Failed to allocate SSGI source. Skipping screen-space diffuse traces.");
		}
	}
}


void DeferredLightingPass::execute(const scene::Camera& camera,
	const DeferredLightingInputs& inputs, ITexture& lighting_target, const RenderPassSettings& passes, EDebugRenderView debug_view)
{
	const bool output_specular = specular_ibl_ != nullptr;
	const bool output_ssgi_source = ssgi_source_lighting_ != nullptr;
	const auto& points = inputs.direct;
	LightingConstants constants = {};
	constants.directional = points.directional;
	const bool direct_only = debug_view == EDebugRenderView::kDirectOnly;
	const bool diffuse_ibl_only = debug_view == EDebugRenderView::kDiffuseIblOnly;
	const uint32_t shadow_strength = std::min(passes.shadows.point_strength_percent, kMaxPointShadowStrengthPercent);
	const uint32_t sky_flag = inputs.sky_irradiance ? kDiffuseSkyIrradiance : 0u;
	constants.flags = (passes.indirect_specular.anti_aliasing ? kSpecularAntiAliasing : 0u) |
		((direct_only || diffuse_ibl_only) ? kIsolateLighting : 0u) |
		(passes.shadows.point_filtering ? 0u : kUnfilteredPointShadows) | sky_flag | (shadow_strength << kPointShadowStrengthShift);

	constants.inverse_view_projection = camera.buildInverseViewProjection(camera.getPosition());
	constants.diffuse_ibl_intensity = !direct_only && (inputs.diffuse_irradiance || inputs.sky_irradiance)
		? inputs.diffuse_ibl_intensity : 0.0f;
	if (!direct_only && !diffuse_ibl_only && inputs.specular_radiance && inputs.specular_brdf_lut)
	{
		constants.specular_mip_count = inputs.specular_radiance->getDesc().mipCount;
	}
	const math::Vector3& camera_position = camera.getPosition();
	constants.camera_position[0] = camera_position.x;
	constants.camera_position[1] = camera_position.y;
	constants.camera_position[2] = camera_position.z;
	const FenceValue previous_use = lighting_fences_[lighting_slot_];
	if (previous_use != 0 && !render_device_.isDirectQueueComplete(previous_use))
	{
		render_device_.waitForDirectQueue(previous_use);
	}
	IBuffer& lighting_buffer = *lighting_buffers_[lighting_slot_];
	used_this_frame_ = true;
	constants.point_shadow_slots = points.slots;
	constants.point_shadow_near_planes = points.near_planes;
	constants.point_shadow_source_radii = points.source_radii;
	constants.point_light_count = points.count;
	constants.point_tile_columns = points.tile_columns;
	lighting_buffer.upload(&constants, sizeof(constants));

	ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "DeferredLighting");
	command_list.requireTextureState(inputs.depth, EResourceState::kShaderResource);
	// Keep the MRT binding order and both transition batches identical for each shader variant.
	const auto lighting = { &lighting_target };
	const auto lighting_ssgi = { &lighting_target, ssgi_source_lighting_.get() };
	const auto reflection = { &lighting_target, specular_ibl_.get(), specular_response_.get() };
	const auto reflection_ssgi = { &lighting_target, specular_ibl_.get(), specular_response_.get(), ssgi_source_lighting_.get() };
	const auto& outputs = output_specular
		? (output_ssgi_source ? reflection_ssgi : reflection)
		: (output_ssgi_source ? lighting_ssgi : lighting);
	command_list.requireTextureStates(outputs, EResourceState::kRenderTarget);
	command_list.setRenderTargets(outputs);
	command_list.setPipelineState(output_specular
		? (output_ssgi_source ? pipelines_.reflection_ssgi : pipelines_.reflection)
		: (output_ssgi_source ? pipelines_.lighting_ssgi : pipelines_.lighting));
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
		DescriptorResource::bufferSRV(&points.lights), DescriptorResource::bufferSRV(&points.masks),
		DescriptorResource::bufferSRV(&points.indices),
	};
	for (uint32_t slot = 0; slot < scene::kMaxPointShadowMaps; ++slot)
	{
		const ITexture* texture = points.shadows[slot].texture;
		descriptors[kLightingTextureCount + kLightingBufferCount + slot] =
			DescriptorResource::textureSRV(texture ? texture : &inputs.black_cube_fallback);
	}
	descriptors[kSkyIrradianceRegister] =
		DescriptorResource::textureSRV(inputs.sky_irradiance ? inputs.sky_irradiance : &inputs.white_fallback);
	descriptors.back() = DescriptorResource::bufferCBV(&lighting_buffer);
	command_list.setDescriptorSet(0, descriptors);
	command_list.draw(3, 0);
	command_list.requireTextureStates(outputs, EResourceState::kShaderResource);
	render_device_.submitCommandList(command_list);
}


void DeferredLightingPass::recordSubmission(FenceValue fence)
{
	if (!used_this_frame_ || fence == 0)
	{
		return;
	}
	used_this_frame_ = false;
	lighting_fences_[lighting_slot_] = fence;
	lighting_slot_ = (lighting_slot_ + 1) % kBackBufferCount;
}


DeferredLightingPass::~DeferredLightingPass()
{
	const FenceValue last_use = *std::max_element(lighting_fences_.begin(), lighting_fences_.end());
	if (last_use != 0 && !render_device_.isDirectQueueComplete(last_use))
	{
		render_device_.waitForDirectQueue(last_use);
	}
}


DeferredLightingPass::DeferredLightingPass(IRenderDevice& render_device, const PipelineStates& pipelines)
	: render_device_(render_device)
	, pipelines_(pipelines)
{}

}  // namespace render
