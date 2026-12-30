#include <engine/asset/assetmanager.h>
#include <engine/asset/meshasset.h>
#include <engine/asset/scenereferences.h>
#include <engine/asset/sceneasset.h>
#include <engine/asset/textureasset.h>
#include <engine/core/asset/meshlod.h>
#include <engine/core/asset/package.h>
#include <engine/core/asset/texturemips.h>
#include <engine/core/jobs/jobmanager.h>
#include <engine/core/utility/buildinfo.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneformat.h>
#include <engine/scene/sceneloader.h>
#include <engine/scene/sceneproducts.h>

#include "materialcooker.hpp"
#include "scenecooker.hpp"
#include "../third_party/tinygltf/source/json.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>


static bool cookScene(core::JobManager& jobs, const std::filesystem::path& package_root,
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
	std::vector<core::JobHandle> preparation;
	for (auto& [path, upload] : uploads)
	{
		const std::vector<asset::MaterialTextureUsage> usage = asset::getMaterialTextureUsage(upload.model->materials, upload.textures.size());
		for (size_t index = 0; index < usage.size(); ++index)
		{
			const auto& image = upload.textures[index];
			if (image.encoded_data.empty() && image.pixel_data.empty() &&
				(!usage[index].srgb || !image.srgb_mips.pixels.empty()) && (!usage[index].usesLinear() || !image.linear_mips.pixels.empty()))
			{
				continue;
			}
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
	return !failed.load(std::memory_order_relaxed);
}


static bool cookModelProducts(const std::filesystem::path& source, const std::filesystem::path& output,
	asset::ECompressionPolicy policy, std::wstring_view mode)
{
	std::string error;
	if (asset::classifyAsset(source) != asset::EAssetType::kModel || !std::filesystem::is_regular_file(source))
	{
		std::fprintf(stderr, "Expected a model source.\n");
		return false;
	}
	const auto metadata = asset::getOrCreateAssetMetadata(source, asset::EAssetType::kModel, error);
	if (!metadata || metadata->type != asset::EAssetType::kModel)
	{
		std::fprintf(stderr, "Invalid model metadata: %s\n", error.c_str());
		return false;
	}
	auto imported = asset::AssetManager::prepareModel({ metadata->guid }, asset::assetPathText(source));
	const auto products = asset::indexModelProducts(imported.model);
	if (mode == L"--material")
	{
		return cookMaterials(source, output, policy, imported, products);
	}
	return cookMeshes(output, policy, imported, products);
}


bool cookMeshes(const std::filesystem::path& output, asset::ECompressionPolicy policy, const asset::ModelImport& imported,
	const asset::ModelProducts& products)
{
	if (products.meshes.empty() || products.meshes.size() != imported.model->primitives.size())
	{
		std::fprintf(stderr, "Expected unique mesh IDs for all primitives. Resolved %zu of %zu.\n",
			products.meshes.size(), imported.model->primitives.size());
		return false;
	}
	for (const auto& [id, mesh] : products.meshes)
	{
		const auto path = output / std::format("{}-{:08x}.bmesh", id.guid.toString(), id.sub_id);
		asset::MeshLods lods;
		if ((asset::canPrepareMeshLods(*imported.model.data, *mesh.data) && !asset::prepareMeshLods(mesh.data->mesh_data, lods)) ||
			!asset::writeMeshAsset(path, id, *mesh.data, policy, &lods))
		{
			std::fprintf(stderr, "Failed to publish mesh '%s'.\n", asset::assetPathText(path).c_str());
			return false;
		}
	}
	std::printf("Cooked %zu mesh products.\n", products.meshes.size());
	return true;
}


// Reimport preserves the project's chosen filenames. Never guess a destination for a new ID.
using ProductPaths = std::map<std::filesystem::path, std::filesystem::path>;

static ProductPaths matchProductPaths(const asset::AssetRegistry& source, const asset::AssetRegistry& project)
{
	ProductPaths paths;
	const auto match = [&](const auto& products, const auto& existing)
	{
		for (const auto& [id, path] : products)
		{
			const auto it = existing.find(id);
			if (it != existing.end()) paths.emplace(path, it->second);
		}
	};
	match(source.meshProducts(), project.meshProducts());
	match(source.materialProducts(), project.materialProducts());
	match(source.textureProducts(), project.textureProducts());
	for (const auto& [guid, record] : source.records())
	{
		const auto* current = project.find(guid);
		if (current && asset::isCookedTexture(current->relative_path) && asset::isCookedTexture(record.relative_path))
		{
			paths.emplace(record.relative_path, current->relative_path);
		}
	}
	return paths;
}


// Stage only the transitive dependencies of the selected binary levels. Never invoke an importer here.
static bool stageProducts(const std::filesystem::path& root, const std::filesystem::path& output, std::span<wchar_t*> levels,
	const asset::AssetRegistry* project = nullptr)
{
	namespace fs = std::filesystem;
	asset::AssetRegistry registry;
	if (!registry.scan(root, asset::EScanMode::kReadOnly, false))
	{
		for (const auto& issue : registry.diagnostics()) LOG_ERROR("Texture cooker", "{}", issue);
		return false;
	}
	scene::SceneFiles files;
	for (const auto* level : levels)
	{
		const fs::path name(level);
		if (name.empty() || name != name.filename() || name == "." || name == "..") return false;
		const auto relative = asset::sceneRelativePath(root, name);
		const auto scene = asset::readSceneAsset(registry.root() / relative);
		if (!scene || !registry.find(scene->id.guid) || registry.find(scene->id.guid)->relative_path != relative ||
			!scene::resolveSceneProducts(registry, *scene, &files))
		{
			LOG_ERROR("Texture cooker", "Cannot stage scene '{}' and its dependencies.", asset::assetPathText(relative));
			return false;
		}
		if (project)
		{
			const auto* previous = project->find(relative);
			if (!previous || previous->metadata.guid != scene->id.guid) return false;
		}
		files.insert(relative);
	}
	std::error_code error;
	const auto paths = project ? matchProductPaths(registry, *project) : ProductPaths{};
	for (const auto& relative : files)
	{
		auto destination = output / relative;
		if (project && relative.extension() != L".bscene")
		{
			const auto it = paths.find(relative);
			if (it == paths.end())
			{
				LOG_ERROR("Texture cooker", "No project path for '{}'. Assign the new asset a path before publishing.",
					asset::assetPathText(relative));
				return false;
			}
			destination = output / it->second;
		}
		fs::create_directories(destination.parent_path(), error);
		if (error || !fs::copy_file(registry.root() / relative, destination, fs::copy_options::none, error)) return false;
	}
	std::printf("Staged %zu existing binary files for %zu levels without conversion.\n", files.size(), levels.size());
	return true;
}


int wmain(int argc, wchar_t* argv[])
{
	core::logBuildInfo();
	if (argc >= 6 && std::wstring_view(argv[1]) == L"--stage-reimport")
	{
		asset::AssetRegistry project;
		return project.scan(argv[4], asset::EScanMode::kReadOnly, false) &&
			stageProducts(argv[2], argv[3], { argv + 5, static_cast<size_t>(argc - 5) }, &project) ? 0 : 1;
	}
	if (argc >= 2 && std::wstring_view(argv[1]) == L"--stage-products")
	{
		return argc >= 5 && stageProducts(argv[2], argv[3], { argv + 4, static_cast<size_t>(argc - 4) }) ? 0 : 1;
	}
	if (argc >= 2 && std::wstring_view(argv[1]) == L"--pack")
	{
		const bool encrypt = argc == 5 && std::wstring_view(argv[4]) == L"--encrypt";
		if (argc != 4 && !encrypt) return 1;
		return asset::Package::create(argv[2], argv[3], encrypt) ? 0 : 1;
	}
	if (argc >= 2 && std::wstring_view(argv[1]) == L"--verify-package")
	{
		if (argc < 4) return 1;
		const auto root = std::filesystem::path(argv[2]);
		const auto package = asset::Package::open(root / asset::kPackageName);
		if (!package) return 1;
		std::vector<char> buffer(256 * 1024);
		for (const auto& [path, entry] : package->entries())
		{
			asset::AssetInput input(root / asset::kPackageName / path);
			for (uint64_t pos = 0; pos < entry.size; pos += buffer.size())
			{
				if (!input.read(buffer.data(), std::min<uint64_t>(buffer.size(), entry.size - pos))) return 1;
			}
		}
		const auto data_root = utility::translateWStringToString(argv[2]);
		if (scene::SceneLoader::listSceneNames(data_root).size() != static_cast<size_t>(argc - 3)) return 1;
		for (int i = 3; i < argc; ++i)
		{
			const auto level = scene::SceneLoader::loadFromFile(utility::translateWStringToString(argv[i]), data_root);
			if (!level || (!level->getEnvironmentPath().empty() &&
				asset::loadEnvironmentImage(level->getEnvironmentPath()).pixels.empty())) return 1;
		}
		std::printf("Verified %zu packaged files, %d scenes.\n", package->entries().size(), argc - 3);
		return 0;
	}
	if (argc >= 2 && std::wstring_view(argv[1]) == L"--scene")
	{
		if (argc != 5)
		{
			std::fprintf(stderr, "Usage: BorealTextureCooker --scene <data-root> <scene-name> <output-root>\n");
			return 1;
		}
		return cookSceneAsset(argv[2], argv[3], argv[4]) ? 0 : 1;
	}
	const std::wstring_view mode = argc >= 2 ? argv[1] : L"";
	const bool model = mode == L"--material" || mode == L"--mesh";
	if (model || (argc >= 2 && std::wstring_view(argv[1]) == L"--texture"))
	{
		asset::TextureBuildOptions options;
		using Policy = asset::ECompressionPolicy;
		bool editor = false;
		bool explicit_policy = false;
		bool valid = argc >= 4;
		for (int i = 4; i < argc && valid; ++i)
		{
			const std::wstring_view option(argv[i]);
			if (option == L"--editor" && !editor && !model)
			{
				editor = true;
				continue;
			}
			if (explicit_policy) valid = false;
			else if (option == L"--store") options.policy = Policy::kStore;
			else if (option == L"--lz4") options.policy = Policy::kFast;
			else if (option == L"--zstd") options.policy = Policy::kBalanced;
			else if (option == L"--max") options.policy = Policy::kMaximum;
			else if (option == L"--auto") options.policy = Policy::kAuto;
			else valid = false;
			explicit_policy = true;
		}
		if (!valid)
		{
			std::fprintf(stderr, "Usage: BorealTextureCooker --mesh|--material <source> <directory> [--store|--lz4|--zstd|--max|--auto]\n"
				"BorealTextureCooker --texture <source.png> <output.btex> [--editor] "
				"[--store|--lz4|--zstd|--max|--auto]\n");
			return 1;
		}
		const std::filesystem::path source(argv[2]);
		const std::filesystem::path output(argv[3]);
		if (model)
		{
			return cookModelProducts(source, output, options.policy, mode) ? 0 : 1;
		}
		std::string error;
		if (asset::classifyAsset(source) != asset::EAssetType::kTexture || _wcsicmp(source.extension().c_str(), L".hdr") == 0 ||
			_wcsicmp(output.extension().c_str(), L".btex") != 0)
		{
			std::fprintf(stderr, "Expected an LDR texture and a .btex destination.\n");
			return 1;
		}
		const auto metadata = asset::getOrCreateAssetMetadata(source, asset::EAssetType::kTexture, error);
		if (!metadata || metadata->type != asset::EAssetType::kTexture)
		{
			std::fprintf(stderr, "Invalid texture metadata: %s\n", error.c_str());
			return 1;
		}
		const auto texture = asset::AssetManager::importTexture(source, *metadata);
		if (editor && texture)
		{
			if (!explicit_policy) options.policy = Policy::kBalanced;
			uint32_t preview = 0;
			while ((std::max(texture->width, texture->height) >> preview) > 256) ++preview;
			options.editor_metadata = nlohmann::json{
				{ "name", asset::assetPathText(source.stem()) },
				{ "source", asset::assetPathText(source.filename()) },
				{ "importer", "TextureImporter" },
				{ "import_version", 1 },
				{ "import_settings", nlohmann::json::parse(metadata->import_settings_json) },
				{ "preview_mip", preview }
			}.dump();
		}
		if (!texture || !asset::writeTextureAsset(output, { metadata->guid }, *texture, options))
		{
			std::fprintf(stderr, "Failed to prepare or publish texture asset.\n");
			return 1;
		}
		return 0;
	}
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
	const std::string data_root = utility::translateWStringToString(argv[1]);
	const uint32_t worker_count = std::clamp(std::thread::hardware_concurrency(), 2u, 9u) - 1u;
	const std::unique_ptr<core::JobManager> jobs = core::JobManager::create(worker_count);
	for (int index = 2; index < argc; ++index)
	{
		if (!cookScene(*jobs, package_root, data_root, utility::translateWStringToString(argv[index])))
		{
			return 1;
		}
	}
	return 0;
}
