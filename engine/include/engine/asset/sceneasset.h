#pragma once

#include <engine/asset/assetmanager.h>
#include <engine/asset/compression.h>

#include <limits>
#include <span>


namespace asset {

struct ObjectDocument
{
	AssetId id;
	std::vector<uint8_t> document;
	uint32_t schema = 3;
};

using SceneAsset = ObjectDocument;


// Product references are shared by the dependency index and the runtime loader.
template<typename Json>
bool readProductIndex(const Json& value, uint32_t& index)
{
	if (!value.is_number_unsigned() || value.template get<uint64_t>() > (std::numeric_limits<uint32_t>::max)()) return false;
	index = value.template get<uint32_t>();
	return true;
}


template<typename Json>
bool readProductIndex(const Json& object, const char* field, uint32_t& index)
{
	const auto it = object.find(field);
	return it != object.end() && readProductIndex(*it, index);
}


template<typename Json>
std::optional<Guid> readProductGuid(const Json& object, const char* field)
{
	const auto it = object.find(field);
	if (it == object.end() || !it->is_string()) return {};
	return Guid::parse(it->template get_ref<const std::string&>());
}


// Reusable models have a distinct container tag and share the object record codec.
std::optional<AssetId> inspectModelAsset(const std::filesystem::path& path);
std::optional<ObjectDocument> readModelAsset(const std::filesystem::path& path);
bool writeModelAsset(const std::filesystem::path& path, AssetId id, std::span<const uint8_t> document);

// Prefer scenes/name.bscene, retaining nested levels from older projects and packages.
std::filesystem::path sceneRelativePath(const std::filesystem::path& root, const std::filesystem::path& name);
std::optional<AssetId> inspectSceneAsset(const std::filesystem::path& path);
std::optional<SceneAsset> readSceneAsset(const std::filesystem::path& path);
bool writeSceneAsset(const std::filesystem::path& path, AssetId id, std::span<const uint8_t> document, ECompressionPolicy policy);
std::optional<AssetId> inspectEnvironmentAsset(const std::filesystem::path& path);
LoadedHdrImage loadEnvironmentImage(const std::string& path);
bool writeEnvironmentAsset(const std::filesystem::path& path, AssetId id, const LoadedHdrImage& image, ECompressionPolicy policy);

}  // namespace asset
