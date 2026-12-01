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


IPipelineState& StaticMeshPipelines::getPipeline(const StaticMeshDraw& draw) const
{
	return *variants[(draw.mirrored ? 2 : 0) + (draw.mesh.double_sided ? 1 : 0)];
}


StaticMeshDrawLists buildStaticMeshDrawLists(const scene::Scene& scene, RenderMeshCache& mesh_cache, const ActorWorldTransforms& previous_transforms,
	const math::Matrix4x4& previous_view_projection, ActorWorldTransforms& current_transforms
#ifndef BOREAL_DEPLOY
	, const std::shared_ptr<scene::StaticMeshActor>& isolated_actor, uint32_t isolated_node
#endif
)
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

#ifndef BOREAL_DEPLOY
		if (isolated_actor && static_mesh_actor != isolated_actor)
		{
			continue;
		}
#endif
		const math::Matrix4x4 actor_world = static_mesh_actor->getTransform().toMatrix4x4();
		const ActorWorldTransforms::const_iterator previous = previous_transforms.find(static_mesh_actor);
		const bool has_history = previous != previous_transforms.end();
		const math::Matrix4x4 previous_actor_world_view_projection = has_history
			? previous_view_projection * previous->second : math::Matrix4x4{};
		const size_t first_opaque_draw = draws.opaque.size();
		for (const scene::MeshSlot& slot : static_mesh_actor->getMeshRenderer().getMeshSlots())
		{
#ifndef BOREAL_DEPLOY
			if (isolated_actor && !static_mesh_actor->isSlotInModelSubtree(slot, isolated_node))
			{
				continue;
			}
#endif
			const RenderMesh* mesh = mesh_cache.getOrCreate(slot.mesh);
			if (mesh)
			{
				ASSERT_MSG_RETURN(mesh->base_color_texture != nullptr, draws, "Base color texture is not initialized");
				const bool translucent = mesh->alpha_mode == asset::EAlphaMode::kBlend;
				StaticMeshDrawList& draw_list = translucent ? draws.translucent : draws.opaque;
				StaticMeshDraw& draw = draw_list.emplace_back(*mesh, actor_world * slot.local_transform, MotionTransformConstants{});
				const math::Matrix4x4& world = draw.world;
#ifndef BOREAL_DEPLOY
				draw.actor_index = static_cast<size_t>(&static_mesh_actor - static_mesh_actors.data());
				draw.node_index = slot.model_node_index;
#endif
				const math::Vector3 axis_x{ world.at(0, 0), world.at(1, 0), world.at(2, 0) };
				const math::Vector3 axis_y{ world.at(0, 1), world.at(1, 1), world.at(2, 1) };
				const math::Vector3 axis_z{ world.at(0, 2), world.at(1, 2), world.at(2, 2) };
				draw.mirrored = axis_x.dot(axis_y.cross(axis_z)) < 0.0f;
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


StaticMeshPipelines createStaticMeshPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& base_desc)
{
	GraphicsPipelineDesc desc = base_desc;
	StaticMeshPipelines pipelines;
	// A reflected object transform reverses the rasterized winding.
	for (size_t index = 0; index < pipelines.variants.size(); ++index)
	{
		desc.rasterizer_state.cull_mode = (index & 1) != 0 ? ECullMode::kNone : ECullMode::kBack;
		desc.rasterizer_state.front_counter_clockwise = (index & 2) != 0;
		pipelines.variants[index] = &pipeline_state_manager.createPipelineState(desc);
	}
	return pipelines;
}


StaticMeshPipelines createMaskedDepthPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& opaque_desc)
{
	GraphicsPipelineDesc desc = opaque_desc;
	desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex | EGraphicsShaderStage::kPixel;
	desc.shader_state.addDefine(L"ALPHA_MASKED", L"1");
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA32_Float);
	desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t));
	return createStaticMeshPipelines(pipeline_state_manager, desc);
}


void drawStaticMeshDepth(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& opaque_pipelines, const StaticMeshPipelines& masked_pipelines)
{
	IPipelineState* current_pipeline = nullptr;
	for (const StaticMeshDraw& draw : draws)
	{
		const bool masked = draw.mesh.material.alpha_cutoff >= 0.0f;
		IPipelineState& pipeline = (masked ? masked_pipelines : opaque_pipelines).getPipeline(draw);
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


#ifndef BOREAL_DEPLOY
void drawStaticMeshIds(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines)
{
	IPipelineState* current_pipeline = nullptr;
	uint32_t id = 1;
	for (const StaticMeshDraw& draw : draws)
	{
		IPipelineState& pipeline = pipelines.getPipeline(draw);
		if (current_pipeline != &pipeline)
		{
			commands.setPipelineState(pipeline);
			current_pipeline = &pipeline;
		}
		bindTransform(commands, draw, view_projection);
		commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture) });
		commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
		commands.setGraphicsRoot32BitConstants(3, 1, &id);
		drawGeometry(commands, draw.mesh);
		++id;
	}
}
#endif


void drawStaticMeshGBuffer(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines)
{
	IPipelineState* current_pipeline = nullptr;
	for (const StaticMeshDraw& draw : draws)
	{
		IPipelineState& pipeline = pipelines.getPipeline(draw);
		if (current_pipeline != &pipeline)
		{
			commands.setPipelineState(pipeline);
			current_pipeline = &pipeline;
		}
		bindTransform(commands, draw, view_projection);
		commands.setGraphicsRoot32BitConstants(3, sizeof(MotionTransformConstants) / sizeof(uint32_t), &draw.motion);
		commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture),
			DescriptorResource::textureSRV(draw.mesh.normal_texture),
			DescriptorResource::textureSRV(draw.mesh.material_texture), DescriptorResource::textureSRV(draw.mesh.emissive_texture),
			DescriptorResource::textureSRV(draw.mesh.occlusion_texture) });
		commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
		drawGeometry(commands, draw.mesh);
	}
}

void drawStaticMeshForward(ICommandList& commands, const StaticMeshDraw& draw, const math::Matrix4x4& view_projection,
	const ITexture& diffuse_irradiance)
{
	bindTransform(commands, draw, view_projection);
	commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture),
		DescriptorResource::textureSRV(draw.mesh.emissive_texture), DescriptorResource::textureSRV(&diffuse_irradiance),
		DescriptorResource::textureSRV(draw.mesh.occlusion_texture) });
	commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
	drawGeometry(commands, draw.mesh);
}

}  // namespace render
