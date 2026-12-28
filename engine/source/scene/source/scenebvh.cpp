#include "scene.h"

#include "resourcemanager.h"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/geometry/bvh.h>

#include <algorithm>


namespace scene {

namespace {

bool appendWorldTriangles(const asset::LoadedMeshData& mesh, const math::Matrix4x4& world, std::vector<geometry::Bvh::Triangle>& triangles)
{
	if (mesh.indices.size() / 3 > geometry::Bvh::kMaxTriangleCount - triangles.size())
	{
		LOG_ERROR("Scene", "The scene geometry exceeds the BVH triangle index limit.");
		return false;
	}

	std::vector<math::Vector3> positions;
	positions.reserve(mesh.vertices.size());
	for (const asset::LoadedMeshData::Vertex& vertex : mesh.vertices)
	{
		const math::Vector4 position = world * math::Vector4{ vertex.position[0], vertex.position[1], vertex.position[2], 1.0f };
		positions.emplace_back(position.x, position.y, position.z);
	}

	for (size_t index = 0; index + 2 < mesh.indices.size(); index += 3)
	{
		const uint32_t a = mesh.indices[index];
		const uint32_t b = mesh.indices[index + 1];
		const uint32_t c = mesh.indices[index + 2];
		ASSERT_MSG_RETURN(a < positions.size() && b < positions.size() && c < positions.size(), false, "Invalid scene BVH triangle index");
		triangles.push_back({ positions[a], positions[b], positions[c] });
	}
	return true;
}

}  // namespace


std::shared_ptr<const geometry::Bvh> Scene::getStaticMeshBvh() const
{
	prepareStaticMeshResources();
	const uint64_t mesh_revision = static_mesh_changes_->revision;
	const uint64_t geometry_revision = resource_manager_->getGeometryRevision();
	if (static_mesh_bvh_ && mesh_revision == bvh_mesh_revision_ && geometry_revision == bvh_geometry_revision_)
	{
		return static_mesh_bvh_;
	}
	collectBvhSources();
	if (static_mesh_bvh_ && pending_bvh_sources_ == bvh_sources_)
	{
		bvh_mesh_revision_ = mesh_revision;
		bvh_geometry_revision_ = geometry_revision;
		return static_mesh_bvh_;
	}

	PROFILE_CPU("Build scene static mesh BVH");
	std::vector<geometry::Bvh::Triangle> triangles;
	std::vector<uint32_t> triangle_offsets;
	triangle_offsets.reserve(pending_bvh_sources_.size());
	for (const BvhSource& source : pending_bvh_sources_)
	{
		triangle_offsets.push_back(static_cast<uint32_t>(triangles.size()));
		if (!appendWorldTriangles(*source.mesh, source.world, triangles))
		{
			return nullptr;
		}
	}

	std::unique_ptr<geometry::Bvh> bvh = geometry::Bvh::create(triangles);
	if (!bvh)
	{
		return nullptr;
	}

	static_mesh_bvh_ = std::move(bvh);
	bvh_mesh_revision_ = mesh_revision;
	bvh_geometry_revision_ = geometry_revision;
	bvh_sources_.swap(pending_bvh_sources_);
	pending_bvh_sources_.clear();
	bvh_triangle_offsets_.swap(triangle_offsets);
	return static_mesh_bvh_;
}


bool Scene::raycastAny(const math::Ray& ray, float min_t, float max_t) const
{
	const auto bvh = getStaticMeshBvh();
	return bvh && bvh->raycastAny(ray, min_t, max_t);
}


bool Scene::raycastClosest(const math::Ray& ray, float min_t, float max_t, StaticMeshRayHit& hit) const
{
	const auto bvh = getStaticMeshBvh();
	geometry::Bvh::Hit triangle_hit;
	if (!bvh || !bvh->raycastClosest(ray, min_t, max_t, triangle_hit))
	{
		return false;
	}

	const auto next = std::upper_bound(bvh_triangle_offsets_.begin(), bvh_triangle_offsets_.end(), triangle_hit.triangle_index);
	const size_t index = static_cast<size_t>(next - bvh_triangle_offsets_.begin() - 1);
	const BvhSource& source = bvh_sources_[index];
	hit = { triangle_hit.t, triangle_hit.barycentrics, static_mesh_actors_[source.actor_index], source.mesh_slot_index,
		triangle_hit.triangle_index - bvh_triangle_offsets_[index] };
	return true;
}


void Scene::collectBvhSources() const
{
	pending_bvh_sources_.clear();
	for (size_t actor_index = 0; actor_index < static_mesh_actors_.size(); ++actor_index)
	{
		const std::shared_ptr<StaticMeshActor>& actor = static_mesh_actors_[actor_index];
		if (!actor || !actor->isVisible())
		{
			continue;
		}

		const math::Matrix4x4 world = actor->getTransform().toMatrix4x4();
		const std::vector<MeshSlot>& slots = actor->getMeshRenderer().getMeshSlots();
		for (size_t slot_index = 0; slot_index < slots.size(); ++slot_index)
		{
			const MeshSlot& slot = slots[slot_index];
			if (slot.role == EMeshRole::kMeshDecal) continue;
			if (const asset::LoadedMeshData* mesh = resource_manager_->findOpaqueMesh(slot.mesh))
			{
				pending_bvh_sources_.push_back({ mesh, world * slot.local_transform, actor_index, slot_index });
			}
		}
	}
}

}  // namespace scene
