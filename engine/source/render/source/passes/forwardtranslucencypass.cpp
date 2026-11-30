#include "forwardtranslucencypass.hpp"

#include "deferredrenderformats.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"

#include <engine/core/utility/profiler.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>

#include <algorithm>


namespace render {

namespace {

struct ForwardLightingConstants
{
	math::Vector3 direction_to_light{};
	uint32_t has_diffuse_irradiance = 0;
	math::Vector3 light_gain{};
};

static_assert(sizeof(ForwardLightingConstants) == 7 * sizeof(uint32_t));

struct SortedDraw
{
	const StaticMeshDraw* draw;
	float view_depth;
};

}  // namespace


std::unique_ptr<ForwardTranslucencyPass> ForwardTranslucencyPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "forward_translucency";
	desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex | EGraphicsShaderStage::kPixel;
	desc.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRGB32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kNormal, ETextureFormat::kRGB32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTangent, ETextureFormat::kRGBA32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 32, 0);
	desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 3 } });
	desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t));
	desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(2, sizeof(ForwardLightingConstants) / sizeof(uint32_t));
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat, EBlendMode::kAlpha);
	desc.output_merger_state.depth_stencil.format = kSceneDepthFormat;
	desc.output_merger_state.depth_stencil.depth_write = false;
	desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kLessEqual;
	desc.rasterizer_state.cull_mode = ECullMode::kBack;
	IPipelineState& single_sided_pipeline = pipeline_state_manager.createPipelineState(desc);
	desc.rasterizer_state.cull_mode = ECullMode::kNone;
	IPipelineState& double_sided_pipeline = pipeline_state_manager.createPipelineState(desc);
	return std::unique_ptr<ForwardTranslucencyPass>(new ForwardTranslucencyPass(render_device, single_sided_pipeline, double_sided_pipeline));
}


void ForwardTranslucencyPass::execute(const StaticMeshDrawList& translucent_draws, const scene::Camera& camera,
	const scene::DirectionalLight& light, const ITexture& diffuse_irradiance, bool has_diffuse_irradiance,
	ITexture& opaque_depth, ITexture& scene_color_hdr) const
{
	if (translucent_draws.empty())
	{
		return;
	}

	PROFILE_CPU("Forward translucency");
	const math::Matrix4x4& view = camera.getViewMatrix();
	std::vector<SortedDraw> sorted_draws;
	sorted_draws.reserve(translucent_draws.size());
	for (const StaticMeshDraw& draw : translucent_draws)
	{
		const math::Vector3& center = draw.mesh.bounds_center;
		const math::Vector4 world_center = draw.world * math::Vector4(center.x, center.y, center.z, 1.0f);
		sorted_draws.push_back({ &draw, (view * world_center).z });
	}
	std::stable_sort(sorted_draws.begin(), sorted_draws.end(), [](const SortedDraw& a, const SortedDraw& b)
	{
		return a.view_depth > b.view_depth;
	});

	ForwardLightingConstants lighting = {};
	lighting.has_diffuse_irradiance = has_diffuse_irradiance;
	if (light.enabled && light.intensity > 0.0f && light.direction_to_light.lengthSq() > 0.0f)
	{
		lighting.direction_to_light = light.direction_to_light.normalize();
		lighting.light_gain = math::Vector3::max(light.color, math::Vector3{}) * light.intensity;
	}

	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Forward translucency");
	commands.transitionTexture(scene_color_hdr, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTargets({ &scene_color_hdr }, &opaque_depth);
	commands.setFullscreenViewport(scene_color_hdr);
	IPipelineState* current_pipeline = nullptr;
	const math::Matrix4x4& view_projection = camera.getViewProjectionMatrix();
	for (const SortedDraw& sorted : sorted_draws)
	{
		const StaticMeshDraw& draw = *sorted.draw;
		IPipelineState& pipeline = draw.mesh.double_sided ? double_sided_pipeline_ : single_sided_pipeline_;
		if (current_pipeline != &pipeline)
		{
			commands.setPipelineState(pipeline);
			commands.setGraphicsRoot32BitConstants(3, sizeof(ForwardLightingConstants) / sizeof(uint32_t), &lighting);
			current_pipeline = &pipeline;
		}
		drawStaticMeshForward(commands, draw, view_projection, diffuse_irradiance);
	}
	commands.transitionTexture(scene_color_hdr, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
}


ForwardTranslucencyPass::ForwardTranslucencyPass(
	IRenderDevice& render_device, IPipelineState& single_sided_pipeline, IPipelineState& double_sided_pipeline)
	: render_device_(render_device)
	, single_sided_pipeline_(single_sided_pipeline)
	, double_sided_pipeline_(double_sided_pipeline)
{}

}  // namespace render
