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
			actor->getMesh() = mesh;
			distant_actor->getMesh() = mesh;
		}
		else
		{
			masked_mesh = std::move(mesh);
		}
	}
	const auto uploads = resources.takePendingModelUploads();
	const auto upload = uploads.find(argv[1]);
	if (model.primitives.size() != 2 || !distant_actor->getMesh().hasResourcePath() || !masked_mesh.hasResourcePath() ||
		upload == uploads.end() || upload->second.model.get() != &model || upload->second.textures.size() != 1 ||
		upload->second.textures.front().pixel_data.empty() || !model.textures.empty() || !resources.takePendingModelUploads().empty())
	{
		std::fputs("Fixture import or the upload handoff failed.\n", stderr);
		return 3;
	}
	scene::MeshSlot& masked_slot = actor->getMeshRenderer().addMeshSlot();
	masked_slot.mesh = std::move(masked_mesh);
	masked_slot.local_transform.at(2, 3) = -1.0f;

	distant_actor->getTransform().position.z = 2.0f;
	scene.addActor(actor);
	scene.addActor(distant_actor);
	const auto initial = scene.getStaticMeshBvh();
	const math::Ray ray = { { 0.0f, 0.0f, -2.0f }, { 0.0f, 0.0f, 1.0f } };
	scene::StaticMeshRayHit hit = {};
	if (!initial || initial->getTriangles().size() != 2 || scene.getStaticMeshBvh() != initial ||
		!scene.raycastClosest(ray, 0.0f, 10.0f, hit) || hit.t != 2.0 || hit.actor != actor ||
		hit.mesh_slot_index != 0 || hit.triangle_index != 0)
	{
		std::fputs("Initial BVH or opaque mesh hit is wrong after the upload handoff.\n", stderr);
		return 4;
	}

	actor->getTransform().position.x = 10.0f;
	if (!scene.raycastClosest(ray, 0.0f, 10.0f, hit) || hit.t != 4.0 || hit.actor != distant_actor ||
		scene.getStaticMeshBvh() == initial || !initial->raycastAny(ray, 0.0f, 3.0f))
	{
		std::fputs("Transform change did not publish a new snapshot.\n", stderr);
		return 5;
	}

	distant_actor->getMeshRenderer().getMeshSlots().front().local_transform.at(2, 3) = 1.0f;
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
	distant_actor->getMesh() = masked_slot.mesh;
	if (scene.raycastAny(ray, 0.0f, 10.0f))
	{
		std::fputs("Replacing the mesh slot did not invalidate its opaque geometry.\n", stderr);
		return 10;
	}

	std::puts("Scene BVH checks passed.");
	return 0;
}
