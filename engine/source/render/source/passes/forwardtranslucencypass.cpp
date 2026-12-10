#include "forwardtranslucencypass.hpp"

#include "deferredrenderformats.hpp"
#include "directionalshadowpass.hpp"
#include "gpumeshcullingpass.hpp"
#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>


namespace render {

namespace {

struct ForwardLightingConstants
{
	math::Vector3 direction_to_light{};
	float diffuse_ibl_intensity = 0.0f;
	math::Vector3 light_gain{};
	uint32_t has_directional_shadows = 0;
	DirectionalShadowSamplingConstants shadow{};
};

constexpr size_t kLightingBufferSize = 256;
static_assert(sizeof(ForwardLightingConstants) == 55 * sizeof(uint32_t));
static_assert(sizeof(ForwardLightingConstants) <= kLightingBufferSize);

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
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 32, 0);
	desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 4 } });
	desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t));
	desc.resource_layout_state[3] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 4, 1 }, DescriptorRange{ DescriptorType::kCBV, 2, 1 } });
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat, EBlendMode::kAlpha);
	desc.output_merger_state.depth_stencil.format = kSceneDepthFormat;
	desc.output_merger_state.depth_stencil.depth_write = false;
	desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kLessEqual;
	StaticMeshPipelines pipelines;
	if (!createStaticMeshPipelines(pipeline_state_manager, desc, pipelines))
	{
		return nullptr;
	}
	desc.shader_state.addDefine(L"BOREAL_GPU_TRANSLUCENCY", L"1");
	desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, sizeof(math::Matrix4x4) / sizeof(uint32_t) + 1, 0);
	desc.resource_layout_state[4] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 5, 2 } });
	StaticMeshPipelines indirect_pipelines;
	if (!createStaticMeshPipelines(pipeline_state_manager, desc, indirect_pipelines))
	{
		return nullptr;
	}

	IBuffer::Desc lighting_desc = {};
	lighting_desc.size = kLightingBufferSize;
	lighting_desc.usage = EBufferUsage::kConstant;
	GpuResourceManager& resources = render_device.getResourceManager();
	std::array<IBuffer*, kBackBufferCount> lighting_buffers{};
	for (IBuffer*& buffer : lighting_buffers)
	{
		buffer = resources.createBuffer(lighting_desc);
		ASSERT_MSG_RETURN_NULL(buffer, "Failed to allocate forward lighting constants");
		SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "ForwardLightingConstants");
	}

	return std::unique_ptr<ForwardTranslucencyPass>(new ForwardTranslucencyPass(render_device, pipelines, indirect_pipelines, lighting_buffers));
}


void ForwardTranslucencyPass::execute(const StaticMeshDrawList& translucent_draws, const scene::Camera& camera,
	const scene::DirectionalLight& light, const ForwardTranslucencyInputs& inputs, const GpuMeshCullingOutput* culling, uint64_t snapshot_version)
{
	PROFILE_CPU("Forward translucency");
	if (!culling)
	{
		const math::Vector3 sort_axis = getTranslucentSortAxis(camera.getViewMatrix());
		if (fallback_snapshot_version_ != snapshot_version || fallback_sort_axis_ != sort_axis)
		{
			fallback_order_ = sortTranslucentDraws(translucent_draws, sort_axis);
			fallback_snapshot_version_ = snapshot_version;
			fallback_sort_axis_ = sort_axis;
		}
	}
	const std::span<const uint32_t> order = culling ? culling->translucent_order : std::span<const uint32_t>(fallback_order_);

	ForwardLightingConstants lighting = {};
	lighting.diffuse_ibl_intensity = inputs.diffuse_ibl_intensity;
	if (light.enabled && light.intensity > 0.0f && light.direction_to_light.lengthSq() > 0.0f)
	{
		lighting.direction_to_light = light.direction_to_light.normalize();
		lighting.light_gain = math::Vector3::max(light.color, math::Vector3{}) * light.intensity;
	}

	if (inputs.shadow_constants)
	{
		lighting.has_directional_shadows = 1;
		lighting.shadow = *inputs.shadow_constants;
	}

	const FenceValue previous_use = lighting_fences_[lighting_slot_];
	if (previous_use != 0 && !render_device_.isDirectQueueComplete(previous_use))
	{
		render_device_.waitForDirectQueue(previous_use);
	}
	IBuffer& lighting_buffer = *lighting_buffers_[lighting_slot_];
	lighting_buffer.upload(&lighting, sizeof(lighting));

	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Forward translucency");
	if (inputs.shadow_constants)
	{
		commands.transitionTexture(inputs.shadow_atlas, EResourceState::kDepthWrite, EResourceState::kShaderResource);
	}
	commands.transitionTexture(inputs.scene_color_hdr, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTargets({ &inputs.scene_color_hdr }, &inputs.opaque_depth);
	commands.setFullscreenViewport(inputs.scene_color_hdr);
	IPipelineState* current_pipeline = nullptr;
	const math::Matrix4x4& view_projection = camera.getViewProjectionMatrix();
	for (uint32_t i = 0; i < order.size(); ++i)
	{
		const StaticMeshDraw& draw = translucent_draws[order[i]];
		IPipelineState& pipeline = (culling ? indirect_pipelines_ : pipelines_).getPipeline(draw);
		if (current_pipeline != &pipeline)
		{
			commands.setPipelineState(pipeline);
			commands.setDescriptorSet(3, { DescriptorResource::textureSRV(&inputs.shadow_atlas), DescriptorResource::bufferCBV(&lighting_buffer) });
			if (culling)
			{
				commands.setDescriptorSet(4, { DescriptorResource::bufferSRV(&culling->transforms),
					DescriptorResource::bufferSRV(&culling->visible_indices) });
			}
			current_pipeline = &pipeline;
		}
		drawStaticMeshForward(commands, draw, view_projection, inputs.diffuse_irradiance, culling, i);
	}
	commands.transitionTexture(inputs.scene_color_hdr, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	if (inputs.shadow_constants)
	{
		commands.transitionTexture(inputs.shadow_atlas, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	}
	render_device_.submitCommandList(commands);
}


void ForwardTranslucencyPass::recordSubmission(FenceValue fence)
{
	lighting_fences_[lighting_slot_] = fence;
	lighting_slot_ = (lighting_slot_ + 1) % kBackBufferCount;
}


ForwardTranslucencyPass::ForwardTranslucencyPass(IRenderDevice& render_device, const StaticMeshPipelines& pipelines,
	const StaticMeshPipelines& indirect_pipelines, const std::array<IBuffer*, kBackBufferCount>& lighting_buffers)
	: render_device_(render_device)
	, pipelines_(pipelines)
	, indirect_pipelines_(indirect_pipelines)
	, lighting_buffers_(lighting_buffers)
{}

}  // namespace render
