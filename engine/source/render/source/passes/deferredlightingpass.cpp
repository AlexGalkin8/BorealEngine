#include "deferredlightingpass.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>

#include <algorithm>


namespace render {

namespace {

struct DirectionalLightConstants
{
	float direction_to_light[3];
	ELightingModel lighting_model;
	float light_gain[3];
	uint32_t has_directional_light;
};

struct PointLightConstants
{
	float position[3];
	float radius;
	float light_gain[3];
	float shadow_near_plane;
};

struct LightingConstants
{
	DirectionalLightConstants directional;
	math::Matrix4x4 inverse_view_projection;
	uint32_t point_light_count;
	float camera_position[3];
	PointLightConstants point_lights[scene::kMaxPointLights];
	float diffuse_ibl_intensity;
	uint32_t specular_mip_count;
	uint32_t flags;
};

constexpr uint32_t kSpecularAntiAliasing = 1u;
constexpr uint32_t kIsolateLighting = 2u;
// The root signature already uses 64 DWORDs. Store the percentage in the second byte of flags.
constexpr uint32_t kPointShadowStrengthShift = 8;
static_assert(kMaxPointShadowStrengthPercent <= 0xff);

static_assert(sizeof(LightingConstants) == 63 * sizeof(uint32_t));
static_assert(scene::kMaxPointLights == 4);

}  // namespace


std::unique_ptr<DeferredLightingPass> DeferredLightingPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc lighting_desc = {};
	lighting_desc.shader_state.shader_name = "deferred_lighting";
	lighting_desc.resource_layout_state[0] =
		RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 12 + scene::kMaxPointLights } });
	lighting_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(LightingConstants) / sizeof(uint32_t));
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
	return std::unique_ptr<DeferredLightingPass>(new DeferredLightingPass(render_device,
		{ *pipeline_state, *ssgi_pipeline_state, *reflection_pipeline_state, *reflection_ssgi_pipeline_state }));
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
	bool output_ssgi_source, EDebugRenderView debug_view) const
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
	for (const scene::PointLight& point : scene.getPointLights())
	{
		if (diffuse_ibl_only || constants.point_light_count == scene::kMaxPointLights)
		{
			break;
		}
		if (!point.enabled || point.radius <= 0.0f || point.intensity <= 0.0f)
		{
			continue;
		}

		const uint32_t slot = constants.point_light_count++;
		constants.point_lights[slot] = {
			{ point.position.x, point.position.y, point.position.z }, point.radius,
			{ std::max(point.color.x, 0.0f) * point.intensity,
			  std::max(point.color.y, 0.0f) * point.intensity,
			  std::max(point.color.z, 0.0f) * point.intensity }, inputs.point_shadow_maps[slot].near_plane,
		};
	}

	const auto shadow_resource = [&inputs](uint32_t slot)
	{
		const ITexture* texture = inputs.point_shadow_maps[slot].texture;
		return DescriptorResource::textureSRV(texture ? texture : &inputs.black_cube_fallback);
	};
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
	command_list.setDescriptorSet(0, { DescriptorResource::textureSRV(&inputs.albedo),
		DescriptorResource::textureSRV(&inputs.world_normal), DescriptorResource::textureSRV(&inputs.depth),
		DescriptorResource::textureSRV(&inputs.material),
		DescriptorResource::textureSRV(inputs.diffuse_irradiance ? inputs.diffuse_irradiance : &inputs.white_fallback),
		DescriptorResource::textureSRV(inputs.specular_radiance ? inputs.specular_radiance : &inputs.black_cube_fallback),
		DescriptorResource::textureSRV(inputs.specular_brdf_lut ? inputs.specular_brdf_lut : &inputs.white_fallback),
		DescriptorResource::textureSRV(&inputs.ambient_occlusion),
		DescriptorResource::textureSRV(&inputs.shadow_visibility),
		DescriptorResource::textureSRV(&inputs.geometric_normal), DescriptorResource::textureSRV(&inputs.emissive),
		DescriptorResource::textureSRV(&inputs.specular),
		shadow_resource(0), shadow_resource(1), shadow_resource(2), shadow_resource(3) });
	command_list.setGraphicsRoot32BitConstants(1, sizeof(LightingConstants) / sizeof(uint32_t), &constants);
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


DeferredLightingPass::DeferredLightingPass(IRenderDevice& render_device, const PipelineStates& pipelines)
	: render_device_(render_device)
	, pipelines_(pipelines)
{}


}  // namespace render
