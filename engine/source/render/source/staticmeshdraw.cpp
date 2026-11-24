#include "staticmeshdraw.hpp"

#include "interface/commandlist.h"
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


StaticMeshDrawList buildStaticMeshDrawList(const scene::Scene& scene, RenderMeshCache& mesh_cache)
{
	StaticMeshDrawList draws;
	const std::vector<std::shared_ptr<scene::StaticMeshActor>>& static_mesh_actors = scene.getStaticMeshActors();
	draws.reserve(static_mesh_actors.size());

	for (const std::shared_ptr<scene::StaticMeshActor>& static_mesh_actor : static_mesh_actors)
	{
		if (!static_mesh_actor || !static_mesh_actor->isVisible())
		{
			continue;
		}

		const math::Matrix4x4 actor_world = static_mesh_actor->getTransform().toMatrix4x4();
		for (const scene::MeshSlot& slot : static_mesh_actor->getMeshRenderer().getMeshSlots())
		{
			const RenderMesh* mesh = mesh_cache.getOrCreate(slot.mesh);
			if (mesh)
			{
				ASSERT_MSG_RETURN(mesh->base_color_texture != nullptr, draws, "Base color texture is not initialized");
				draws.push_back({ *mesh, actor_world * slot.local_transform });
			}
		}
	}

	return draws;
}


void drawStaticMeshDepth(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection)
{
	for (const StaticMeshDraw& draw : draws)
	{
		bindTransform(commands, draw, view_projection);
		drawGeometry(commands, draw.mesh);
	}
}


void drawStaticMeshGBuffer(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection)
{
	for (const StaticMeshDraw& draw : draws)
	{
		bindTransform(commands, draw, view_projection);
		commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture),
			DescriptorResource::textureSRV(draw.mesh.normal_texture),
			DescriptorResource::textureSRV(draw.mesh.metallic_roughness_texture) });
		commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
		drawGeometry(commands, draw.mesh);
	}
}

}  // namespace render
