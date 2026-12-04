#include "skypass.hpp"

#include "deferredrenderformats.hpp"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"

#include <engine/core/utility/assert.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>
#include "pipelinestatemanager.hpp"


namespace render {

namespace {

struct SkyConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Vector3 sun_direction;
	float sun_intensity;
	math::Vector3 sun_color;
};

static_assert(sizeof(SkyConstants) == 23 * sizeof(uint32_t));

class HdrSkyPass final : public ISkyPass
{
public:
	HdrSkyPass(IRenderDevice& render_device, IPipelineState& pipeline_state)
		: render_device_(render_device)
		, pipeline_state_(pipeline_state)
	{}

	void execute(const scene::Camera& camera, ITexture& depth_texture, ITexture& lighting_target,
		const ITexture* environment_radiance, const scene::DirectionalLight* sun) override
	{
		if (!environment_radiance)
		{
			return;
		}

		SkyConstants constants = {};
		constants.inverse_view_projection = camera.buildInverseViewProjection(math::Vector3(0.0f, 0.0f, 0.0f));
		if (sun && sun->enabled && sun->intensity > 0.0f && sun->direction_to_light.lengthSq() > 0.0f)
		{
			constants.sun_direction = sun->direction_to_light.normalize();
			constants.sun_intensity = sun->intensity;
			constants.sun_color = sun->color;
		}
		ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "Sky");
		command_list.transitionTexture(lighting_target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		command_list.setRenderTarget(lighting_target, &depth_texture);
		command_list.setPipelineState(pipeline_state_);
		command_list.setFullscreenViewport(lighting_target);
		command_list.setDescriptorSet(0, { DescriptorResource::textureSRV(environment_radiance) });
		command_list.setGraphicsRoot32BitConstants(1, sizeof(SkyConstants) / sizeof(uint32_t), &constants);
		command_list.draw(3, 0);
		command_list.transitionTexture(lighting_target, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		render_device_.submitCommandList(command_list);
	}

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
};

}  // namespace


std::unique_ptr<ISkyPass> ISkyPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc sky_desc = {};
	sky_desc.shader_state.shader_name = "sky";
	sky_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	sky_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(SkyConstants) / sizeof(uint32_t));
	sky_desc.output_merger_state.addRenderTarget(kSceneLightingFormat);
	sky_desc.output_merger_state.depth_stencil.format = kSceneDepthFormat;
	sky_desc.output_merger_state.depth_stencil.depth_write = false;
	sky_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(sky_desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to create the sky pipeline");
	return std::make_unique<HdrSkyPass>(render_device, *pipeline_state);
}

}  // namespace render
