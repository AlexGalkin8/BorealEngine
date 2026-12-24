#include <engine/asset/scenereferences.h>
#include <engine/core/asset/meshlod.h>
#include <engine/core/asset/texturemips.h>
#include <engine/core/jobs/jobmanager.h>
#include <engine/core/utility/buildinfo.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneformat.h>
#include <engine/scene/sceneloader.h>

#include "../third_party/tinygltf/source/json.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>


static bool cookScene(core::JobManager& jobs, const std::filesystem::path& package_root, const std::filesystem::path& mesh_lod_root,
	const std::string& data_root, const std::string& scene_name)
{
	const std::unique_ptr<scene::Scene> scene = scene::SceneLoader::loadFromFile(scene_name, data_root);
	if (!scene)
	{
		LOG_ERROR("Texture cooker", "Could not import packaged level '{}'.", scene_name);
		return false;
	}

	scene::ResourceManager::ModelUploads uploads = scene->getResourceManager().takePendingModelUploads([](const std::string&)
	{
		return false;
	});
	std::atomic<bool> failed{ false };
	std::atomic<size_t> cooked{ 0 };
	std::atomic<size_t> cooked_lods{ 0 };
	std::vector<core::JobHandle> preparation;
	for (auto& [path, upload] : uploads)
	{
		for (const asset::LoadedPrimitiveData& primitive : upload.model->primitives)
		{
			if (asset::canPrepareMeshLods(*upload.model, primitive))
			{
				preparation.push_back(jobs.schedule("Cook mesh LODs", [&failed, &cooked_lods, &mesh_lod_root, &path, &primitive]()
				{
					asset::MeshLods lods;
					if (!asset::prepareMeshLods(primitive.mesh_data, lods, mesh_lod_root, asset::EMeshLodPreparation::kCook))
					{
						LOG_ERROR("Texture cooker", "Could not stage LODs for mesh {} from '{}'.", primitive.mesh_index, path);
						failed.store(true, std::memory_order_relaxed);
						return;
					}
					cooked_lods.fetch_add(std::ranges::count_if(lods, [](const asset::MeshLod& lod) { return !lod.indices.empty(); }),
						std::memory_order_relaxed);
				}));
			}
		}
		const std::vector<asset::MaterialTextureUsage> usage = asset::getMaterialTextureUsage(upload.model->materials, upload.textures.size());
		for (size_t index = 0; index < usage.size(); ++index)
		{
			if (!usage[index].srgb && !usage[index].usesLinear())
			{
				continue;
			}
			preparation.push_back(jobs.schedule("Cook material texture",
				[&failed, &cooked, &package_root, &path, &texture = upload.textures[index], texture_usage = usage[index]]()
				{
					if (!asset::prepareMaterialTexture(texture, texture_usage, package_root, asset::ETexturePreparation::kCook))
					{
						LOG_ERROR("Texture cooker", "Could not stage BC mips for texture '{}' from '{}'.", texture.uri, path);
						failed.store(true, std::memory_order_relaxed);
						return;
					}
					const size_t count = static_cast<size_t>(texture.linear_mips.compression != asset::EMaterialTextureCompression::kNone)
						+ static_cast<size_t>(texture.srgb_mips.compression != asset::EMaterialTextureCompression::kNone);
					cooked.fetch_add(count, std::memory_order_relaxed);
				}));
		}
	}
	for (const core::JobHandle& job : preparation)
	{
		job.wait();
	}
	std::printf("Staged %zu BC mip chains for '%s'.\n", cooked.load(std::memory_order_relaxed), scene_name.c_str());
	std::printf("Staged %zu simplified mesh LODs for '%s'.\n", cooked_lods.load(std::memory_order_relaxed), scene_name.c_str());
	return !failed.load(std::memory_order_relaxed);
}


int wmain(int argc, wchar_t* argv[])
{
	core::logBuildInfo();
	if (argc == 5 && std::wstring_view(argv[1]) == L"--resolve-assets")
	{
		std::ifstream input(std::filesystem::path(argv[3]), std::ios::binary);
		auto document = nlohmann::ordered_json::parse(input, nullptr, false);
		std::string error = scene::getSceneFormatError(document);
		if (!error.empty() || !asset::resolveSceneReferences(document, argv[2], error, true))
		{
			std::fprintf(stderr, "%s\n", error.c_str());
			return 1;
		}
		std::ofstream output(std::filesystem::path(argv[4]), std::ios::binary);
		output << document.dump();
		output.close();
		return output ? 0 : 1;
	}
	if (argc < 3)
	{
		LOG_ERROR("Texture cooker", "Usage: BorealTextureCooker <staged-data-root> <level> [level ...]");
		return 1;
	}

	const std::filesystem::path package_root = std::filesystem::path(argv[1]) / asset::kPackagedTextureDirectory;
	const std::filesystem::path mesh_lod_root = std::filesystem::path(argv[1]) / asset::kPackagedMeshLodDirectory;
	const std::string data_root = utility::translateWStringToString(argv[1]);
	const uint32_t worker_count = std::clamp(std::thread::hardware_concurrency(), 2u, 9u) - 1u;
	const std::unique_ptr<core::JobManager> jobs = core::JobManager::create(worker_count);
	for (int index = 2; index < argc; ++index)
	{
		if (!cookScene(*jobs, package_root, mesh_lod_root, data_root, utility::translateWStringToString(argv[index])))
		{
			return 1;
		}
	}
	return 0;
}
