#include "staticmeshdraw.hpp"

#include "interface/commandlist.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"

#include <engine/core/utility/assert.h>
#include <engine/scene/actor.h>
#include <engine/scene/scene.h>


namespace render {

namespace {

struct CameraObjectConstants
{
	math::Matrix4x4 world;
	math::Matrix4x4 view_projection;
};

static_assert(sizeof(CameraObjectConstants) == 32 * sizeof(uint32_t));


void bindTransform(ICommandList& commands, const StaticMeshDraw& draw, const math::Matrix4x4& view_projection)
{
	const CameraObjectConstants constants = { draw.world, view_projection };
	commands.setGraphicsRoot32BitConstants(0, sizeof(CameraObjectConstants) / sizeof(uint32_t), &constants);
}


void drawGeometry(ICommandList& commands, const RenderMesh& mesh)
{
	commands.setVertexBuffer(*mesh.vertex_buffer, mesh.vertex_stride);
	commands.setIndexBuffer(*mesh.index_buffer);
	commands.drawIndexed(mesh.index_count, 0, 0);
}

}  // namespace


StaticMeshDrawLists buildStaticMeshDrawLists(const scene::Scene& scene, RenderMeshCache& mesh_cache, const ActorWorldTransforms& previous_transforms,
	const math::Matrix4x4& previous_view_projection, ActorWorldTransforms& current_transforms)
{
	StaticMeshDrawLists draws;
	const std::vector<std::shared_ptr<scene::StaticMeshActor>>& static_mesh_actors = scene.getStaticMeshActors();
	draws.opaque.reserve(static_mesh_actors.size());

	for (const std::shared_ptr<scene::StaticMeshActor>& static_mesh_actor : static_mesh_actors)
	{
		if (!static_mesh_actor || !static_mesh_actor->isVisible())
		{
			continue;
		}

		const math::Matrix4x4 actor_world = static_mesh_actor->getTransform().toMatrix4x4();
		const ActorWorldTransforms::const_iterator previous = previous_transforms.find(static_mesh_actor);
		const bool has_history = previous != previous_transforms.end();
		const math::Matrix4x4 previous_actor_world_view_projection = has_history
			? previous_view_projection * previous->second : math::Matrix4x4{};
		const size_t first_opaque_draw = draws.opaque.size();
		for (const scene::MeshSlot& slot : static_mesh_actor->getMeshRenderer().getMeshSlots())
		{
			const RenderMesh* mesh = mesh_cache.getOrCreate(slot.mesh);
			if (mesh)
			{
				ASSERT_MSG_RETURN(mesh->base_color_texture != nullptr, draws, "Base color texture is not initialized");
				const bool translucent = mesh->alpha_mode == asset::EAlphaMode::kBlend;
				StaticMeshDrawList& draw_list = translucent ? draws.translucent : draws.opaque;
				StaticMeshDraw& draw = draw_list.emplace_back(*mesh, actor_world * slot.local_transform, MotionTransformConstants{});
				if (!translucent && has_history)
				{
					draw.motion.previous_world_view_projection = previous_actor_world_view_projection * slot.local_transform;
					draw.motion.has_history = 1;
				}
			}
		}
		if (draws.opaque.size() != first_opaque_draw)
		{
			current_transforms.emplace(static_mesh_actor, actor_world);
		}
	}

	return draws;
}


IPipelineState& createMaskedDepthPipeline(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& opaque_desc)
{
	GraphicsPipelineDesc desc = opaque_desc;
	desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex | EGraphicsShaderStage::kPixel;
	desc.shader_state.addDefine(L"ALPHA_MASKED", L"1");
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA32_Float);
	desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t));
	return pipeline_state_manager.createPipelineState(desc);
}


void drawStaticMeshDepth(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	IPipelineState& opaque_pipeline, IPipelineState& masked_pipeline)
{
	IPipelineState* current_pipeline = nullptr;
	for (const StaticMeshDraw& draw : draws)
	{
		const bool masked = draw.mesh.material.alpha_cutoff >= 0.0f;
		IPipelineState& pipeline = masked ? masked_pipeline : opaque_pipeline;
		if (current_pipeline != &pipeline)
		{
			commands.setPipelineState(pipeline);
			current_pipeline = &pipeline;
		}
		bindTransform(commands, draw, view_projection);
		if (masked)
		{
			commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture) });
			commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
		}
		drawGeometry(commands, draw.mesh);
	}
}


void drawStaticMeshGBuffer(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection)
{
	for (const StaticMeshDraw& draw : draws)
	{
		bindTransform(commands, draw, view_projection);
		commands.setGraphicsRoot32BitConstants(3, sizeof(MotionTransformConstants) / sizeof(uint32_t), &draw.motion);
		commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture),
			DescriptorResource::textureSRV(draw.mesh.normal_texture),
			DescriptorResource::textureSRV(draw.mesh.material_texture), DescriptorResource::textureSRV(draw.mesh.emissive_texture) });
		commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
		drawGeometry(commands, draw.mesh);
	}
}

void drawStaticMeshForward(ICommandList& commands, const StaticMeshDraw& draw, const math::Matrix4x4& view_projection,
	const ITexture& diffuse_irradiance)
{
	bindTransform(commands, draw, view_projection);
	commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture),
		DescriptorResource::textureSRV(draw.mesh.emissive_texture), DescriptorResource::textureSRV(&diffuse_irradiance) });
	commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
	drawGeometry(commands, draw.mesh);
}

}  // namespace render
