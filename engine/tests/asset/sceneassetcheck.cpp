#include <engine/asset/sceneasset.h>
#include <engine/asset/materialasset.h>
#include <engine/asset/meshasset.h>
#include <engine/scene/actor.h>
#include <engine/scene/camera.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>

#include <algorithm>
#include <cstdio>
#include <limits>
#include <set>


namespace {

namespace fs = std::filesystem;


bool checkMalformedDocuments(const fs::path& root)
{
	const auto path = root / "invalid.bscene";
	const auto guid = asset::Guid::generate();
	if (!guid) return false;
	const auto rejected = [&](std::initializer_list<uint8_t> bytes)
	{
		return asset::writeSceneAsset(path, { *guid }, std::span(bytes.begin(), bytes.size()), asset::ECompressionPolicy::kMaximum) &&
			!asset::readSceneAsset(path) && fs::remove(path);
	};
	return rejected({ 0x61, 0xff }) && rejected({ 0x9b, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff });
}


bool checkEmbeddedLods(const fs::path& root, const asset::AssetRegistry& registry)
{
	const auto path = root / "lod_roundtrip.bmesh";
	for (const auto& [id, relative] : registry.meshProducts())
	{
		auto primitive = asset::readMeshAsset(root / relative, id);
		if (!primitive) return false;
		auto& lods = primitive->mesh_lods;
		if (lods[0].indices.empty()) continue;
		// Simplification may skip the first target. Preserve the second level's actual index.
		lods[1] = std::move(lods[0]);
		lods[0] = {};
		if (!asset::writeMeshAsset(path, id, *primitive)) return false;
		const auto result = asset::readMeshAsset(path, id);
		if (!result || !result->mesh_lods[0].indices.empty() || result->mesh_lods[1].indices != lods[1].indices ||
			result->mesh_lods[1].error != lods[1].error) return false;
		const float error = lods[1].error;
		lods[1].error = std::numeric_limits<float>::infinity();
		if (asset::writeMeshAsset(path, id, *primitive)) return false;
		lods[1].error = error;
		lods[1].indices.front() = static_cast<uint32_t>(primitive->mesh_data.vertices.size());
		if (asset::writeMeshAsset(path, id, *primitive)) return false;
		fs::resize_file(path, fs::file_size(path) - 1);
		if (asset::readMeshAsset(path, id)) return false;
		return fs::remove(path);
	}
	return false;
}


bool check(const fs::path& root, const std::string& name)
{
	const auto data = asset::assetPathText(root);
	const auto names = scene::SceneLoader::listSceneNames(data);
	if (std::ranges::find(names, name) == names.end()) return false;
	std::map<fs::path, fs::path> samples;
	const std::set<fs::path> allowed{ ".bscene", ".bmesh", ".bmat", ".btex" };
	std::vector<fs::path> files;
	for (const auto& entry : fs::recursive_directory_iterator(root))
	{
		if (entry.is_regular_file()) files.push_back(entry.path());
	}
	fs::path environment;
	for (auto path : files)
	{
		const auto extension = path.extension();
		if (!allowed.contains(extension)) return false;
		if (extension != ".bscene")
		{
			const auto renamed = path.parent_path() / (asset::Guid::generate()->toString() + extension.string());
			fs::rename(path, renamed);
			path = renamed;
		}
		if (extension == ".btex" && asset::inspectEnvironmentAsset(path)) environment = path;
		else samples[extension] = path;
	}
	if (samples.size() != allowed.size() || environment.empty()) return false;
	samples["hdr"] = environment;
	const auto product = asset::inspectSceneAsset(samples.at(".bscene"));
	asset::AssetRegistry registry;
	if (!product || !registry.scan(root, asset::EScanMode::kReadOnly) || !registry.find(product->guid)) return false;
	if (!checkMalformedDocuments(root) || !checkEmbeddedLods(root, registry)) return false;

	const auto loaded = scene::SceneLoader::loadFromFile(name, data);
	if (!loaded || loaded->getName() != name || !loaded->hasCamera() || loaded->getStaticMeshActors().empty()) return false;
	const auto& actor_transform = loaded->getStaticMeshActors().front()->getTransform();
	if (actor_transform.scale.x != 5.0f || loaded->getCamera().getPosition().y != 1.8f) return false;
	const auto sky = asset::loadEnvironmentImage(loaded->getEnvironmentPath());
	if (sky.pixels.empty()) return false;
	size_t slots = 0;
	for (const auto& actor : loaded->getStaticMeshActors())
	{
		slots += actor->getMeshRenderer().getMeshSlots().size();
	}
	const auto uploads = loaded->getResourceManager().takePendingModelUploads([](const auto&) { return false; });
	size_t lod_count = 0, meshes = 0, textures = 0, bindings = 0, instances = 0;
	for (const auto& [key, upload] : uploads)
	{
		const auto& model = *upload.model;
		meshes += model.primitives.size();
		instances += model.mesh_instances.size();
		textures += upload.textures.size();
		if (upload.mesh_lods.size() != model.primitives.size()) return false;
		for (size_t i = 0; i < model.primitives.size(); ++i)
		{
			const auto& primitive = model.primitives[i];
			size_t previous = primitive.mesh_data.indices.size();
			for (const auto& lod : upload.mesh_lods[i])
			{
				if (lod.indices.empty()) continue;
				if (lod.indices.size() >= previous || lod.indices.size() % 3 ||
					std::ranges::max(lod.indices) >= primitive.mesh_data.vertices.size()) return false;
				previous = lod.indices.size();
				++lod_count;
			}
			if (primitive.mesh_data.vertices.empty() || primitive.mesh_data.indices.empty()) return false;
		}
		for (const auto& material : model.materials)
		{
			for (const auto& slot : asset::kMaterialSlots)
			{
				const auto index = material.*slot.index;
				if (index < 0) continue;
				const auto& texture = upload.textures.at(index);
				if ((slot.srgb ? texture.srgb_mips : texture.linear_mips).pixels.empty() || !texture.encoded_data.empty()) return false;
				++bindings;
			}
		}
	}
	std::printf("Loaded %zu slots, %zu meshes, %zu instances, %zu textures, %zu bindings, HDR %ux%u.\n",
		slots, meshes, instances, textures, bindings, sky.width, sky.height);
	std::printf("Loaded %zu embedded mesh LODs.\n", lod_count);
	if (lod_count != 2 || slots != 52 || meshes != 52 || textures != 13 || bindings != 21 ||
		instances != 52 || loaded->getExposureEv() != 1.0f) return false;
	auto& scene_file = samples.at(".bscene");
	const auto relocated = root / "relocated.bscene";
	fs::rename(scene_file, relocated);
	const auto by_guid = scene::SceneLoader::loadByGuid(product->guid, data);
	if (!by_guid || by_guid->getName() != name || by_guid->getStaticMeshActors().size() != loaded->getStaticMeshActors().size()) return false;
	std::puts("Loaded relocated scene by GUID.");
	scene_file = relocated;
	for (const auto& [extension, path] : samples)
	{
		auto hidden = path;
		hidden += ".off";
		fs::rename(path, hidden);
		const auto incomplete = scene::SceneLoader::loadByGuid(product->guid, data);
		fs::rename(hidden, path);
		if (incomplete) return false;
	}
	std::puts("Rejected missing scene, mesh, material, texture and environment.");
	return true;
}

}  // namespace


int wmain(int argc, wchar_t** argv)
{
	return argc == 3 && check(argv[1], asset::assetPathText(argv[2])) ? 0 : 1;
}
