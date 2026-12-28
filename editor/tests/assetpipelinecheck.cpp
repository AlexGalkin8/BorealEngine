#include "../source/levelstorage.h"

#include <engine/asset/assetmanager.h>
#include <engine/asset/scenereferences.h>
#include <engine/core/asset/texturemips.h>
#include <engine/core/asset/meshlod.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>

#include <json.hpp>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <fstream>
#include <stdexcept>


namespace {

namespace fs = std::filesystem;

void require(bool success, const std::string& message)
{
	if (!success)
	{
		throw std::runtime_error(message);
	}
}


void checkProducts()
{
	using namespace asset;
	auto data = std::make_shared<LoadedModelData>();
	data->materials.resize(2);
	data->materials[0].name = "Stone";
	data->materials[1].name = "Glass";
	data->nodes.resize(1);
	data->nodes.front().name = "Column";
	data->nodes.front().mesh_indices = { 0 };
	data->primitives.resize(1);
	data->primitives.front().material_index = 0;
	const AssetHandle<LoadedModelData> handle{ { Guid::generate().value() }, data };
	const auto before = indexModelProducts(handle);
	std::swap(data->materials[0], data->materials[1]);
	data->primitives.front().material_index = 1;
	const auto after = indexModelProducts(handle);
	require(before.meshes.size() == 1 && after.meshes.size() == 1 && before.meshes.begin()->first == after.meshes.begin()->first,
		"Stable named mesh product");
	require(before.materials.size() == 2 && after.materials.size() == 2 && before.materials.begin()->first == after.materials.begin()->first,
		"Material IDs changed after reordering");
	data->materials[0].name = "Stone";
	const auto duplicate = indexModelProducts(handle);
	require(!duplicate.conflicts.empty() && duplicate.materials.empty(), "Ambiguous product names");
}


void corrupt(const fs::path& path)
{
	std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
	file.seekg(-1, std::ios::end);
	const int byte = file.get();
	require(byte >= 0, "Read cache payload");
	file.seekp(-1, std::ios::end);
	file.put(static_cast<char>(byte ^ 1));
	file.close();
	require(file.good(), "Corrupt cache payload");
}


void checkDerivedData()
{
	using namespace asset;
	const fs::path root = fs::absolute("cooked");
	require(_wputenv_s(L"BOREAL_MESH_LOD_CACHE_DIR", root.c_str()) == 0, "Isolate mesh import cache");
	LoadedMeshData mesh;
	for (uint32_t i = 0; i < 33 * 33; ++i)
	{
		LoadedMeshData::Vertex vertex{};
		vertex.position[0] = static_cast<float>(i % 33);
		vertex.position[1] = static_cast<float>(i / 33);
		vertex.normal[2] = 1;
		mesh.vertices.push_back(vertex);
		if (i % 33 < 32 && i / 33 < 32)
		{
			mesh.indices.insert(mesh.indices.end(), { i, i + 1, i + 33, i + 33, i + 1, i + 34 });
		}
	}
	std::atomic<int> cooked = 0;
	{
		std::array<std::jthread, 12> workers;
		for (auto& worker : workers)
		{
			worker = std::jthread([&]
			{
				MeshLods output;
				if (prepareMeshLods(mesh, output) && !output[0].indices.empty())
				{
					++cooked;
				}
			});
		}
	}
	require(cooked == 12, "Concurrent cooking of identical geometry");
	MeshLods lods;
	const auto lod_path = fs::directory_iterator(root / "v3")->path();
	corrupt(lod_path);
	require(prepareMeshLods(mesh, lods) && !lods[0].indices.empty(), "Rebuild corrupt import cache");
	MeshLods cached;
	require(prepareMeshLods(mesh, cached) && cached[0].indices == lods[0].indices, "Reuse regenerated LOD");

	const auto texture = [&root](ETexturePreparation mode)
	{
		LoadedTextureData image;
		image.width = image.height = 16;
		image.component_count = 4;
		image.pixel_data.resize(1024, 128);
		require(prepareMaterialTexture(image, { .srgb = true }, root, mode), "Prepare texture");
		return image.srgb_mips.compression;
	};
	require(texture(ETexturePreparation::kCook) == EMaterialTextureCompression::kBC1, "Cook BC");
	corrupt(fs::directory_iterator(root / "bc-directxtex-v2")->path());
	require(texture(ETexturePreparation::kRuntime) == EMaterialTextureCompression::kNone, "Corrupt BC should fall back to RGBA");
	require(texture(ETexturePreparation::kCook) == EMaterialTextureCompression::kBC1 &&
		texture(ETexturePreparation::kRuntime) == EMaterialTextureCompression::kBC1, "Recook BC");
}


void run(const fs::path& scratch)
{
	using namespace asset;
	require(fs::create_directory(scratch), "Use a new temporary directory");
	const auto source = fs::absolute("samples/borealshowcase/authoring");
	fs::current_path(scratch);
	checkProducts();
	checkDerivedData();
	fs::create_directories("data/scenes/cornell_box_spheres/models");
	fs::create_directories("data/environments");
	const fs::path scene_path = "scenes/cornell_box_spheres/cornell_box_spheres.json";
	const fs::path model = "scenes/cornell_box_spheres/models/cornell_box_spheres.glb";
	const fs::path environment = "environments/cornell_black.hdr";
	// Keep the migration fixture path-based even though Showcase now uses GUIDs.
	auto legacy = nlohmann::json::parse(std::ifstream(source / scene_path));
	require(legacy.contains("environment_id") && legacy.at("models").at(0).contains("asset_id"), "Showcase GUIDs");
	std::string resolution_error;
	require(resolveSceneReferences(legacy, source, resolution_error, true), resolution_error);
	require(fs::equivalent(legacy.at("models").at(0).at("path").get<std::string>(), source / model), "Showcase model GUID");
	require(legacy.at("environment") == environment.generic_string(), "Showcase environment GUID");
	legacy.at("models").at(0).erase("path");
	std::ofstream("data" / scene_path) << legacy.dump(2);
	for (const auto& path : { model, environment })
	{
		fs::copy_file(source / path, "data" / path);
	}
	auto level = scene::SceneLoader::loadFromFile("cornell_box_spheres", "data");
	require(level && !level->getStaticMeshActors().empty(), "Legacy scene import");
	std::string error;
	auto layout = editor::loadOutlinerLayout("data" / scene_path, *level);
	require(editor::saveLevel("data" / scene_path, *level, layout, error), "Save scene " + error);
	auto doc = nlohmann::json::parse(std::ifstream("data" / scene_path));
	require(doc.at("environment_id").is_string() && doc.at("models").at(0).at("asset_id").is_string(), "Stamp references");

	const fs::path moved = "models/relocated].glb";
	fs::create_directory("data/models");
	fs::rename("data" / model, "data" / moved);
	fs::rename(fs::path("data" / model) += ".meta", fs::path("data" / moved) += ".meta");
	std::ofstream("data" / model) << "Unrelated file now occupying the old path";
	fs::rename("data" / environment, "data/sky.hdr");
	fs::rename(fs::path("data" / environment) += ".meta", "data/sky.hdr.meta");
	std::ofstream("data" / environment) << "Another unrelated replacement";

	require(editor::saveLevel("data" / scene_path, *level, layout, error), "Save after relocation with the scene still open");
	const auto relocated = nlohmann::json::parse(std::ifstream("data" / scene_path));
	require(relocated.at("models").at(0).at("asset_id") == doc.at("models").at(0).at("asset_id") &&
		relocated.at("environment_id") == doc.at("environment_id"), "Keep migrated IDs across repeated saves");
	require(relocated.at("environment") == "sky.hdr" && relocated.at("models").at(0).at("path") == "data/models/relocated].glb",
		"Refresh path hints by GUID");
	require(!fs::exists(fs::path("data" / model) += ".meta") && !fs::exists(fs::path("data" / environment) += ".meta"),
		"Do not import unrelated replacements");

	AssetRegistry registry;
	require(registry.scan("data", EScanMode::kReadOnly), "Read-only registry scan");
	require(registry.records().size() == 3 && !registry.find(model), "Do not create sidecars at runtime");
	require(registry.find(moved) && registry.find(moved)->referenced_by.size() == 1, "Reverse reference");
	require(registry.find(scene_path)->dependencies.size() == 2, "Scene dependencies");
	AssetManager manager(registry);
	auto handle = manager.loadModel({ registry.find(moved)->metadata.guid });
	require(handle && manager.loadModel(handle.id).data == handle.data, "Typed cache reuse");
	const auto products = indexModelProducts(handle);
	for (const auto& [id, mesh] : products.meshes)
	{
		require(manager.loadMesh(id).data == mesh.data, "Mesh alias");
	}
	for (const auto& [id, material] : products.materials)
	{
		require(manager.loadMaterial(id).data == material.data, "Material alias");
	}
	require(!manager.loadEnvironment(handle.id), "Reject type mismatch");
	require(manager.loadEnvironment({ registry.find("sky.hdr")->metadata.guid }).data != nullptr, "HDR importer");

	auto reopened = scene::SceneLoader::loadFromFile("cornell_box_spheres", "data");
	require(reopened && !reopened->getStaticMeshActors().empty() && reopened->getEnvironmentPath() == "data/sky.hdr", "Relocation by GUID");
	auto reopened_layout = editor::loadOutlinerLayout("data" / scene_path, *reopened);
	fs::copy_file("data/models/relocated].glb.meta", "data/scenes/cornell_box_spheres/models/cornell_box_spheres.glb.meta");
	require(!scene::SceneLoader::loadFromFile("cornell_box_spheres", "data"), "Ambiguous GUID");
	require(!editor::saveLevel("data" / scene_path, *reopened, reopened_layout, error), "Reject ambiguous IDs on save");
	fs::remove("data/scenes/cornell_box_spheres/models/cornell_box_spheres.glb.meta");
	fs::rename("data/sky.hdr.meta", "data/sky.off");
	require(!scene::SceneLoader::loadFromFile("cornell_box_spheres", "data"), "Missing GUID");
	require(!editor::saveLevel("data" / scene_path, *reopened, reopened_layout, error) && !fs::exists("data/sky.hdr.meta"),
		"Do not regenerate a missing GUID on save");
	require(nlohmann::json::parse(std::ifstream("data" / scene_path)) == relocated, "Failed saves leave scene intact");
	fs::rename("data/sky.off", "data/sky.hdr.meta");
	reopened->setEnvironmentPath("data/environments/cornell_black.hdr");
	require(editor::saveLevel("data" / scene_path, *reopened, reopened_layout, error), "Explicitly select a different environment");
	require(nlohmann::json::parse(std::ifstream("data" / scene_path)).at("environment_id") != doc.at("environment_id"), "Changed environment ID");
	reopened->setEnvironmentPath("data/sky.hdr");
	require(editor::saveLevel("data" / scene_path, *reopened, reopened_layout, error), "Undo environment selection");
	require(nlohmann::json::parse(std::ifstream("data" / scene_path)).at("environment_id") == doc.at("environment_id"), "Restored environment ID");
	fs::create_directory("fixtures");
	std::ofstream("fixtures/a.gltf") << R"({"images":[{"uri":"a%20b.png"}],"buffers":[{"uri":"a.bin"}]})";
	std::ofstream("fixtures/a b.png") << "source";
	AssetRegistry fixtures;
	require(!fixtures.scan("fixtures", EScanMode::kImport), "Missing external buffer");
	std::ofstream("fixtures/a.bin") << "buffer";
	// One uncompressed BGR texel in a TGA source.
	constexpr unsigned char kPixel[] = { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 24, 0, 1, 2, 3 };
	std::ofstream("fixtures/tex.tga", std::ios::binary).write(reinterpret_cast<const char*>(kPixel), sizeof(kPixel));
	require(fixtures.scan("fixtures", EScanMode::kImport) && fixtures.find("a.gltf")->dependencies.size() == 2, "glTF dependencies");
	AssetManager textures(fixtures);
	const auto pixel = textures.loadTexture({ fixtures.find("tex.tga")->metadata.guid });
	require(pixel && pixel->srgb_mips.pixels.size() == 4 && pixel->srgb_mips.pixels[0] == 3, "Standalone texture import");
}

}  // namespace


int main(int argc, char** argv)
{
	try
	{
		require(argc == 2, "Pass a fresh scratch directory");
		run(argv[1]);
		std::puts("Asset pipeline checks passed.");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
