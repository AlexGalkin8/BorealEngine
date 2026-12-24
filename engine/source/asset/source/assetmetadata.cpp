#include <engine/asset/assetregistry.h>

#include "../../../third_party/tinygltf/source/json.hpp"

#include <fstream>
#include <utility>

#include <windows.h>


namespace asset {

namespace {

using Json = nlohmann::json;

constexpr std::pair<EAssetType, std::string_view> kTypes[] = {
	{ EAssetType::kModel, "model" },
	{ EAssetType::kTexture, "texture" },
	{ EAssetType::kMaterial, "material" },
	{ EAssetType::kScene, "scene" },
};


std::filesystem::path metadataPath(std::filesystem::path source)
{
	source += ".meta";
	return source;
}

}  // namespace


std::string_view translateAssetTypeToString(EAssetType type)
{
	for (const auto& [value, name] : kTypes)
	{
		if (type == value)
		{
			return name;
		}
	}
	return {};
}


std::optional<AssetMetadata> readAssetMetadata(const std::filesystem::path& source, std::string& error)
{
	error.clear();
	std::ifstream file(metadataPath(source), std::ios::binary);
	if (!file)
	{
		error = "Cannot open asset metadata.";
		return std::nullopt;
	}
	const Json document = Json::parse(file, nullptr, false);
	if (!document.is_object() || file.bad())
	{
		error = "Expected a metadata JSON object.";
		return std::nullopt;
	}
	const auto version = document.find("format_version");
	if (version == document.end() || !version->is_number_unsigned() || *version != AssetMetadata::kFormatVersion)
	{
		error = "Missing or unsupported asset metadata format_version.";
		return std::nullopt;
	}
	const auto id = document.find("guid");
	const auto guid = id != document.end() && id->is_string() ? Guid::parse(id->get_ref<const std::string&>()) : std::nullopt;
	if (!guid)
	{
		error = "Invalid asset GUID.";
		return std::nullopt;
	}
	const auto settings = document.find("import_settings");
	if (settings != document.end() && !settings->is_object())
	{
		error = "Expected an import_settings object.";
		return std::nullopt;
	}
	const auto type = document.find("type");
	for (const auto& [value, name] : kTypes)
	{
		if (type != document.end() && type->is_string() && type->get_ref<const std::string&>() == name)
		{
			return AssetMetadata{ *guid, value, settings == document.end() ? "{}" : settings->dump() };
		}
	}
	error = "Unknown asset type.";
	return std::nullopt;
}


std::optional<AssetMetadata> getOrCreateAssetMetadata(const std::filesystem::path& source, EAssetType type, std::string& error)
{
	error.clear();
	const auto type_name = translateAssetTypeToString(type);
	std::error_code ec;
	if (type_name.empty() || source.extension() == ".meta" || !std::filesystem::is_regular_file(source, ec))
	{
		error = "Expected an existing asset source and a known type.";
		return std::nullopt;
	}

	const auto path = metadataPath(source);
	if (!std::filesystem::exists(path, ec))
	{
		const auto guid = Guid::generate();
		if (ec || !guid)
		{
			error = "Cannot inspect metadata or generate an asset GUID.";
			return std::nullopt;
		}

		const Json document = {
			{ "format_version", AssetMetadata::kFormatVersion },
			{ "guid", guid->toString() },
			{ "type", type_name },
			{ "import_settings", Json::object() },
		};
		auto temporary = path;
		temporary += "." + guid->toString() + ".tmp";
		std::ofstream output(temporary, std::ios::binary);
		output << document.dump(2) << '\n';
		output.close();
		// Publish only complete files. A concurrent importer may already own the final name.
		if (output && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH))
		{
			return AssetMetadata{ *guid, type };
		}
		std::filesystem::remove(temporary, ec);
		if (!std::filesystem::exists(path, ec))
		{
			error = "Cannot create asset metadata.";
			return std::nullopt;
		}
	}

	auto metadata = readAssetMetadata(source, error);
	if (metadata && metadata->type != type)
	{
		error = "Asset type differs from existing metadata.";
		return std::nullopt;
	}
	return metadata;
}

}  // namespace asset
