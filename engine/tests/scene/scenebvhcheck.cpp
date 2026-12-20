#include <engine/geometry/bvh.h>
#include <engine/math/ray.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/scene.h>

#include <cstdio>
#include <fstream>


int main(int argc, char** argv)
{
	if (argc != 2)
	{
		std::fputs("Pass a scratch .gltf path for the test fixture.\n", stderr);
		return 1;
	}

	std::ofstream fixture(argv[1]);
	fixture << R"({
	"asset":{"version":"2.0"},
	"buffers":[{"uri":"data:application/octet-stream;base64,AACAvwAAgL8AAAAAAACAPwAAgL8AAAAAAAAAAAAAgD8AAAAA","byteLength":36}],
	"bufferViews":[{"buffer":0,"byteLength":36,"target":34962}],
	"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[-1,-1,0],"max":[1,1,0]}],
	"images":[{"uri":"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAAD0lEQVR4AQEEAPv/AIBAIAIkAOERiGDpAAAAAElFTkSuQmCC"}],
	"textures":[{"source":0}],
	"materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}},{"alphaMode":"MASK","alphaCutoff":0.5}],
	"meshes":[{"primitives":[{"attributes":{"POSITION":0},"material":0},{"attributes":{"POSITION":0},"material":1}]}],
	"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0
})";
	fixture.close();
	if (!fixture)
	{
		return 2;
	}

	scene::Scene scene("scene BVH");
	scene::ResourceManager& resources = scene.getResourceManager();
	const auto& model = resources.getOrLoadModel("triangles", argv[1]);
	auto actor = std::make_shared<scene::StaticMeshActor>("near");
	auto distant_actor = std::make_shared<scene::StaticMeshActor>("far");
	scene::MeshHandle masked_mesh;
	for (const asset::LoadedPrimitiveData& primitive : model.primitives)
	{
		scene::MeshHandle mesh{ argv[1], scene::EMeshPrimitive::kTriangle, primitive.mesh_index, primitive.primitive_index };
		if (resources.findOpaqueMesh(mesh))
		{
			actor->setMesh(mesh);
			distant_actor->setMesh(mesh);
		}
		else
		{
			masked_mesh = std::move(mesh);
		}
	}
	const auto has_gpu_model = [](const std::string&) { return false; };
	const auto uploads = resources.takePendingModelUploads(has_gpu_model);
	const auto upload = uploads.find(argv[1]);
	if (model.primitives.size() != 2 || !distant_actor->getMesh().hasResourcePath() || !masked_mesh.hasResourcePath() ||
		upload == uploads.end() || upload->second.model.get() != &model || upload->second.textures.size() != 1 ||
		!model.textures.empty() || !resources.takePendingModelUploads(has_gpu_model).empty())
	{
		std::fputs("Fixture import or the upload handoff failed.\n", stderr);
		return 3;
	}
	const asset::LoadedTextureData& texture = upload->second.textures.front();
	if (texture.width != 1 || texture.height != 1 || (texture.pixel_data.empty() && texture.encoded_data.empty()))
	{
		std::fputs("The upload lost the 1x1 texture or its deferred image data.\n", stderr);
		return 3;
	}
	scene::MeshSlot masked_slot;
	masked_slot.mesh = std::move(masked_mesh);
	masked_slot.local_transform.at(2, 3) = -1.0f;
	std::vector<scene::MeshSlot> slots = actor->getMeshRenderer().getMeshSlots();
	slots.push_back(masked_slot);
	actor->setMeshSlots(std::move(slots));

	distant_actor->setPosition({ 0.0f, 0.0f, 2.0f });
	scene.addActor(actor);
	scene.addActor(distant_actor);
	const std::shared_ptr<const uint64_t> revision = scene.getStaticMeshRevision();
	const uint64_t initial_revision = *revision;
	const auto initial = scene.getStaticMeshBvh();
	distant_actor->setTransform(distant_actor->getTransform());
	distant_actor->setVisible(true);
	if (*revision != initial_revision || scene.getStaticMeshBvh() != initial)
	{
		std::fputs("Unchanged mesh state invalidated the snapshot.\n", stderr);
		return 11;
	}
	const math::Ray ray = { { 0.0f, 0.0f, -2.0f }, { 0.0f, 0.0f, 1.0f } };
	scene::StaticMeshRayHit hit = {};
	if (!initial || initial->getTriangles().size() != 2 || scene.getStaticMeshBvh() != initial ||
		!scene.raycastClosest(ray, 0.0f, 10.0f, hit) || hit.t != 2.0 || hit.actor != actor ||
		hit.mesh_slot_index != 0 || hit.triangle_index != 0)
	{
		std::fputs("Initial BVH or opaque mesh hit is wrong after the upload handoff.\n", stderr);
		return 4;
	}

	actor->setPosition({ 10.0f, 0.0f, 0.0f });
	if (*revision == initial_revision)
	{
		std::fputs("Transform edit did not change the scene mesh revision.\n", stderr);
		return 12;
	}
	if (!scene.raycastClosest(ray, 0.0f, 10.0f, hit) || hit.t != 4.0 || hit.actor != distant_actor ||
		scene.getStaticMeshBvh() == initial || !initial->raycastAny(ray, 0.0f, 3.0f))
	{
		std::fputs("Transform change did not publish a new snapshot.\n", stderr);
		return 5;
	}

	auto slot = distant_actor->getMeshRenderer().getMeshSlots().front();
	slot.local_transform.at(2, 3) = 1.0f;
	distant_actor->setMeshSlot(0, slot);
	if (!scene.raycastClosest(ray, 0.0f, 10.0f, hit) || hit.t != 5.0)
	{
		std::fputs("The BVH ignored the mesh slot transform.\n", stderr);
		return 6;
	}

	distant_actor->setVisible(false);
	if (scene.raycastAny(ray, 0.0f, 10.0f))
	{
		std::fputs("Hidden geometry still occludes the ray.\n", stderr);
		return 7;
	}
	distant_actor->setVisible(true);
	scene.removeActor(distant_actor);
	if (scene.raycastAny(ray, 0.0f, 10.0f))
	{
		std::fputs("Removed geometry still occludes the ray.\n", stderr);
		return 8;
	}
	scene.insertStaticMeshActor(distant_actor, 0);
	if (!scene.raycastClosest(ray, 0.0f, 10.0f, hit) || hit.actor != distant_actor)
	{
		std::fputs("Reinserted geometry was not restored to the BVH.\n", stderr);
		return 9;
	}
	const scene::MeshHandle opaque_mesh = distant_actor->getMesh();
	distant_actor->setMesh(masked_slot.mesh);
	if (scene.raycastAny(ray, 0.0f, 10.0f))
	{
		std::fputs("Replacing the mesh slot did not invalidate its opaque geometry.\n", stderr);
		return 10;
	}

	scene::Scene shared_scene("shared mesh revision test");
	shared_scene.addActor(distant_actor);
	const auto shared_revision = shared_scene.getStaticMeshRevision();
	const uint64_t before_shared_move = *shared_revision;
	distant_actor->setPosition({ 0.0f, 0.0f, 3.0f });
	if (*shared_revision != before_shared_move + 1)
	{
		std::fputs("A shared actor did not invalidate its second scene.\n", stderr);
		return 13;
	}
	scene.removeActor(distant_actor);
	const uint64_t detached_revision = *revision;
	distant_actor->setVisible(false);
	if (*revision != detached_revision || *shared_revision != before_shared_move + 2)
	{
		std::fputs("Removing a shared actor detached the wrong scene.\n", stderr);
		return 14;
	}

	scene::Scene handle_scene("mesh handle without prior import");
	auto handle_actor = std::make_shared<scene::StaticMeshActor>("handle actor");
	handle_scene.addActor(handle_actor);
	if (handle_scene.raycastAny(ray, 0.0f, 10.0f))
	{
		std::fputs("An empty actor unexpectedly occluded a ray.\n", stderr);
		return 15;
	}
	handle_actor->setMesh(opaque_mesh);
	if (!handle_scene.raycastClosest(ray, 0.0f, 10.0f, hit) || hit.actor != handle_actor || hit.t != 2.0f ||
		!handle_scene.getResourceManager().takePendingModelUploads(has_gpu_model).contains(argv[1]) ||
		!handle_scene.getResourceManager().takePendingModelUploads(has_gpu_model).empty())
	{
		std::fputs("A mesh handle did not register both the BVH source and the render upload.\n", stderr);
		return 16;
	}

	std::puts("Scene BVH checks passed.");
	return 0;
}
