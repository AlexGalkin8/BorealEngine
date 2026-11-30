#include "directionalshadowpass.hpp"

#include "deferredrenderformats.hpp"

#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"

#include <engine/scene/camera.h>
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/math/projection.h>
#include <engine/scene/scene.h>


namespace render {

struct DepthProjectionConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 view_projection;
	float depth_bias;
};

static_assert(sizeof(DepthProjectionConstants) == 33 * sizeof(uint32_t));


std::unique_ptr<DirectionalShadowPass> DirectionalShadowPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	ITexture::Desc desc = {};
	desc.width = 2048;
	desc.height = desc.width;
	desc.format = kDirectionalShadowMapFormat;
	ITexture* shadow_map = render_device.getResourceManager().createTexture(desc);
	ASSERT_MSG_RETURN_NULL(shadow_map, "Failed to allocate the directional shadow map");
	SET_RENDER_OBJECT_DEBUG_NAME(*shadow_map, "DirectionalShadowMap");

	GraphicsPipelineDesc shadow_depth_desc = {};
	shadow_depth_desc.shader_state.shader_name = "directional_shadow_depth";
	shadow_depth_desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex;
	shadow_depth_desc.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRGB32_Float);
	shadow_depth_desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 32, 0);
	shadow_depth_desc.output_merger_state.depth_stencil.format = desc.format;
	const StaticMeshPipelines depth_pipelines = createStaticMeshPipelines(pipeline_state_manager, shadow_depth_desc);
	const StaticMeshPipelines masked_depth_pipelines = createMaskedDepthPipelines(pipeline_state_manager, shadow_depth_desc);

	GraphicsPipelineDesc shadow_resolve_desc = {};
	shadow_resolve_desc.shader_state.shader_name = "shadow_resolve";
	shadow_resolve_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 3 } });
	shadow_resolve_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(DepthProjectionConstants) / sizeof(uint32_t));
	shadow_resolve_desc.output_merger_state.addRenderTarget(kDirectionalShadowVisibilityFormat);
	shadow_resolve_desc.output_merger_state.depth_stencil.depth_enable = false;
	shadow_resolve_desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState& resolve_pipeline = pipeline_state_manager.createPipelineState(shadow_resolve_desc);

	return std::unique_ptr<DirectionalShadowPass>(new DirectionalShadowPass(
		render_device, depth_pipelines, masked_depth_pipelines, resolve_pipeline, *shadow_map));
}


void DirectionalShadowPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kDirectionalShadowVisibilityFormat;
	desc.render_target = true;
	targets.allocate(output_, desc, "DirectionalShadowVisibility");
}


bool DirectionalShadowPass::execute(const scene::DirectionalLight& light, const scene::Camera& camera,
	ITexture& depth_texture, const ITexture& world_normal, bool show_shadow_map, const StaticMeshDrawList& draws)
{
	const bool has_shadow = light.enabled && light.intensity > 0.0f && light.direction_to_light.lengthSq() > 0.0f;
	if (!has_shadow && !show_shadow_map)
	{
		return false;
	}

	ITexture& shadow_map = getShadowMap();
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "DirectionalShadow");
	commands.setDepthStencil(shadow_map);
	commands.clearDepthStencil(shadow_map);
	if (has_shadow)
	{
		const math::Matrix4x4 view_projection = buildLightViewProjection(light);
		commands.setFullscreenViewport(shadow_map);
		drawStaticMeshDepth(commands, draws, view_projection, depth_pipelines_, masked_depth_pipelines_);
		commands.transitionTexture(shadow_map, EResourceState::kDepthWrite, EResourceState::kShaderResource);

		ITexture& visibility = getOutput();
		commands.transitionTexture(depth_texture, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		commands.transitionTexture(visibility, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		constexpr float kWorldDepthBias = 0.0256f;
		const float depth_bias = kWorldDepthBias / (2.0f * light.shadow_width);
		recordResolve(commands, camera, view_projection, depth_texture, world_normal, depth_bias);
		commands.transitionTexture(visibility, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		commands.transitionTexture(depth_texture, EResourceState::kShaderResource, EResourceState::kDepthWrite);
		commands.transitionTexture(shadow_map, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	}
	render_device_.submitCommandList(commands);
	return has_shadow;
}


math::Matrix4x4 DirectionalShadowPass::buildLightViewProjection(const scene::DirectionalLight& light) const
{
	const float width = light.shadow_width;
	const math::Vector3 direction = light.direction_to_light.normalize();
	const math::Vector3 up = std::abs(direction.y) < 0.99f ? math::Vector3(0.0f, 1.0f, 0.0f) : math::Vector3(0.0f, 0.0f, 1.0f);
	const math::Vector3& center = light.shadow_center;
	return math::orthographicLH(width, width, 0.0f, 2.0f * width) * math::lookAtLH(center + direction * width, center, up);
}


void DirectionalShadowPass::recordResolve(ICommandList& commands, const scene::Camera& camera,
	const math::Matrix4x4& light_view_projection, const ITexture& depth, const ITexture& world_normal, float depth_bias) const
{
	ITexture& output = getOutput();
	const DepthProjectionConstants constants = {
		camera.buildInverseViewProjection(camera.getPosition()), light_view_projection, depth_bias
	};
	commands.setRenderTarget(output);
	commands.setPipelineState(resolve_pipeline_);
	commands.setFullscreenViewport(output);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&shadow_map_),
		DescriptorResource::textureSRV(&world_normal) });
	commands.setGraphicsRoot32BitConstants(1, sizeof(DepthProjectionConstants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
}


DirectionalShadowPass::DirectionalShadowPass(IRenderDevice& render_device, const StaticMeshPipelines& depth_pipelines,
	const StaticMeshPipelines& masked_depth_pipelines, IPipelineState& resolve_pipeline, ITexture& shadow_map)
	: render_device_(render_device)
	, depth_pipelines_(depth_pipelines)
	, masked_depth_pipelines_(masked_depth_pipelines)
	, resolve_pipeline_(resolve_pipeline)
	, shadow_map_(shadow_map)
{}


}  // namespace render
