#include <engine/asset/assetmanager.h>
#include <engine/asset/textureasset.h>
#include <engine/asset/sceneasset.h>

#include <engine/core/asset/gltfloader.h>
#include <engine/core/asset/texturemips.h>

#include "../../../third_party/tinygltf/source/json.hpp"
#include "../../../third_party/tinygltf/source/stb_image.h"

#include <fstream>
#include <limits>


namespace asset {

ModelImport AssetManager::splitModel(AssetId id, LoadedModelData data)
{
	auto textures = std::move(data.textures);
	return { { id, std::make_shared<LoadedModelData>(std::move(data)) }, std::move(textures) };
}


ModelImport AssetManager::prepareModel(AssetId id, const std::string& path, std::shared_ptr<const LoadedModelData> cached)
{
	if (cached)
	{
		return { { id, std::move(cached) }, std::nullopt };
	}
	return splitModel(id, importModel(path, true));
}


LoadedModelData AssetManager::importModel(const std::string& path, bool defer_textures)
{
	return asset::loadModel(path, defer_textures);
}


LoadedModelData AssetManager::importMaterial(const std::string& path)
{
	return loadMaterialsFromGltf(path);
}


AssetHandle<LoadedModelData> AssetManager::loadModel(AssetId id)
{
	const AssetRecord* record = registry_.find(id.guid);
	if (!record || id.sub_id || record->metadata.type != EAssetType::kModel)
	{
		return {};
	}
	auto& weak = models_[id];
	if (auto model = weak.lock())
	{
		return { id, model };
	}
	auto model = std::make_shared<LoadedModelData>();
	*model = importModel(assetPathText(registry_.root() / record->relative_path), false);
	if (model->primitives.empty())
	{
		return {};
	}
	weak = model;
	return { id, model };
}


AssetHandle<LoadedHdrImage> AssetManager::loadEnvironment(AssetId id)
{
	const AssetRecord* record = registry_.find(id.guid);
	if (!record || id.sub_id || record->metadata.type != EAssetType::kTexture)
	{
		return {};
	}
	auto& weak = environments_[id];
	if (auto image = weak.lock())
	{
		return { id, image };
	}
	auto image = std::make_shared<LoadedHdrImage>(loadEnvironmentImage(assetPathText(registry_.root() / record->relative_path)));
	if (image->pixels.empty())
	{
		return {};
	}
	weak = image;
	return { id, image };
}

AssetHandle<LoadedTextureData> AssetManager::loadTexture(AssetId id)
{
	const auto& products_by_id = registry_.textureProducts();
	const auto it = products_by_id.find(id);
	if (id.sub_id && it == products_by_id.end())
	{
		const auto products = indexModelProducts(loadModel({ id.guid }));
		const auto found = products.textures.find(id);
		return found == products.textures.end() ? AssetHandle<LoadedTextureData>{} : found->second;
	}
	const AssetRecord* record = registry_.find(id.guid);
	if (!id.sub_id && (!record || record->metadata.type != EAssetType::kTexture))
	{
		return {};
	}
	auto& weak = textures_[id];
	if (auto texture = weak.lock())
	{
		return { id, texture };
	}
	const auto& relative = id.sub_id ? it->second : record->relative_path;
	const auto path = registry_.root() / relative;
	auto product = isCookedTexture(path) ? readTextureAsset(path, id) : importTexture(path, record->metadata);
	if (!product)
	{
		return {};
	}
	product->uri = assetPathText(relative);
	auto texture = std::make_shared<LoadedTextureData>(std::move(*product));
	weak = texture;
	return { id, texture };
}


std::optional<LoadedTextureData> AssetManager::importTexture(const std::filesystem::path& path, const AssetMetadata& metadata)
{
	std::ifstream input(path, std::ios::binary | std::ios::ate);
	const std::streamoff length = input.tellg();
	if (length <= 0 || length > std::numeric_limits<int>::max() || _wcsicmp(path.extension().c_str(), L".hdr") == 0)
	{
		return {};
	}
	LoadedTextureData texture;
	texture.uri = assetPathText(path);
	texture.encoded_data.resize(length);
	input.seekg(0);
	int width = 0, height = 0, channels = 0;
	if (!input.read(reinterpret_cast<char*>(texture.encoded_data.data()), length) ||
		!stbi_info_from_memory(texture.encoded_data.data(), static_cast<int>(length), &width, &height, &channels)
		|| width <= 0 || height <= 0 || width > 16384 || height > 16384)
	{
		return {};
	}
	texture.width = width;
	texture.height = height;
	texture.component_count = channels;
	const auto settings = nlohmann::json::parse(metadata.import_settings_json, nullptr, false);
	MaterialTextureUsage usage;
	usage.normal = settings.contains("normal") && settings["normal"] == true;
	usage.srgb = !usage.normal && (!settings.contains("srgb") || settings["srgb"] != false);
	usage.color_alpha = channels == 2 || channels == 4;
	usage.metallic_roughness = !usage.srgb && !usage.normal;
	if (!prepareMaterialTexture(texture, usage))
	{
		return {};
	}
	return texture;
}

}  // namespace asset
