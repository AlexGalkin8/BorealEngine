#include "dependencies.hpp"

#include "../../../third_party/tinygltf/source/json.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>

#include <windows.h>


namespace asset {

namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

std::string field(const Json& object, const char* key)
{
	const auto value = object.find(key);
	return value != object.end() && value->is_string() ? value->get<std::string>() : std::string{};
}


Json readDocument(std::ifstream& input, bool binary)
{
	if (!binary)
	{
		return Json::parse(input, nullptr, false);
	}
	uint32_t header[5]{};
	input.seekg(0, std::ios::end);
	const auto length = input.tellg();
	input.seekg(0);
	if (!input.read(reinterpret_cast<char*>(header), sizeof(header)) || header[0] != 0x46546c67 || header[1] != 2 ||
		header[2] != length || header[4] != 0x4e4f534a || header[3] > header[2] - sizeof(header))
	{
		return {};
	}
	std::string chunk(header[3], '\0');
	if (!input.read(chunk.data(), chunk.size()))
	{
		return {};
	}
	return Json::parse(chunk, nullptr, false);
}


std::string decodeUri(std::string_view uri)
{
	std::string decoded;
	for (size_t i = 0; i < uri.size(); ++i)
	{
		if (uri[i] == '%' && i + 2 < uri.size())
		{
			uint8_t byte = 0;
			const auto end = uri.data() + i + 3;
			const auto parsed = std::from_chars(end - 2, end, byte, 16);
			if (parsed.ptr == end && parsed.ec == std::errc{})
			{
				decoded += static_cast<char>(byte);
				i += 2;
				continue;
			}
		}
		decoded += uri[i];
	}
	return decoded;
}

}  // namespace


void collectDependencies(const AssetRegistry& registry, AssetRecord& record, std::vector<std::string>& diagnostics)
{
	if (record.metadata.type == EAssetType::kTexture)
	{
		return;
	}
	const fs::path& path = record.relative_path;
	const auto extension = path.extension().wstring();
	// FBX dependency discovery requires the importer. The registry only indexes its source.
	if (_wcsicmp(extension.c_str(), L".fbx") == 0)
	{
		return;
	}
	const auto report = [&](const std::string& message) { diagnostics.push_back(assetPathText(path) + ": " + message); };
	std::set<fs::path> dependencies;
	const auto add = [&](const fs::path& candidate)
	{
		const auto relative = candidate.lexically_normal();
		std::error_code ec;
		if (relative.empty() || relative.has_root_path() || *relative.begin() == ".." ||
			relative.native().find(L'\0') != std::wstring::npos || !fs::is_regular_file(registry.root() / relative, ec))
		{
			report("Unavailable dependency " + assetPathText(relative));
			return;
		}
		const auto* target = registry.find(relative);
		dependencies.insert(target ? target->relative_path : relative);
	};
	const auto addExternal = [&](const std::string& name)
	{
		// OBJ/MTL bytes and percent-decoded glTF URIs may not be valid UTF-8.
		if (name.empty() || name.find('\0') != std::string::npos || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.c_str(), -1, nullptr, 0))
		{
			report("Invalid dependency path");
			return;
		}
		add(path.parent_path() / assetPath(name));
	};

	std::ifstream input(registry.root() / path, std::ios::binary);
	if (!input)
	{
		report("Cannot open source");
		return;
	}
	if (_wcsicmp(extension.c_str(), L".obj") == 0 || record.metadata.type == EAssetType::kMaterial)
	{
		std::string line;
		while (std::getline(input, line))
		{
			std::istringstream stream(line.substr(0, line.find('#')));
			std::string key, token;
			stream >> key;
			if (key == "mtllib")
			{
				while (stream >> std::quoted(token))
				{
					addExternal(token);
				}
			}
			else if (key.starts_with("map_") || key == "bump" || key == "norm" || key == "disp" || key == "decal" || key == "refl")
			{
				std::string last;
				while (stream >> std::quoted(token))
				{
					last = token;
				}
				addExternal(last);
			}
		}
	}
	else
	{
		const Json doc = readDocument(input, _wcsicmp(extension.c_str(), L".glb") == 0);
		if (!doc.is_object())
		{
			report("Invalid source document");
			return;
		}
		if (record.metadata.type == EAssetType::kScene)
		{
			const auto reference = [&](const Json& entry, const char* id, EAssetType expected, const fs::path& fallback)
			{
				if (entry.contains(id))
				{
					const auto guid = Guid::parse(field(entry, id));
					const auto* target = guid ? registry.find(*guid) : nullptr;
					if (target && target->metadata.type == expected)
					{
						add(target->relative_path);
					}
					else
					{
						report("Unresolved or incompatible GUID " + field(entry, id));
					}
				}
				else if (!fallback.empty())
				{
					add(fallback);
				}
			};
			reference(doc, "environment_id", EAssetType::kTexture, assetPath(field(doc, "environment")));
			for (const char* layer : { "terrain_material", "terrain_cover", "foliage" })
			{
				if (doc.contains(layer))
				{
					reference(doc[layer], "asset_id", EAssetType::kModel, assetPath(field(doc[layer], "asset")));
				}
			}
			const auto dir = fs::path("scenes") / assetPath(field(doc, "scene_path")) / "models";
			if (doc.contains("models") && doc["models"].is_array())
			{
				for (const auto& model : doc["models"])
				{
					const auto custom = assetPath(field(model, "path"));
					const auto relative = (registry.root().parent_path() / custom).lexically_normal().lexically_relative(registry.root());
					reference(model, "asset_id", EAssetType::kModel, custom.empty() ? dir / assetPath(field(model, "name")) : relative);
				}
			}
			else
			{
				for (const auto* key : { "model_name", "model_path", "model" })
				{
					if (!field(doc, key).empty())
					{
						add(dir / assetPath(field(doc, key)));
						break;
					}
				}
			}
		}
		else
		{
			for (const auto* list : { "buffers", "images" })
			{
				if (!doc.contains(list) || !doc[list].is_array())
				{
					continue;
				}
				for (const auto& entry : doc[list])
				{
					const auto uri = field(entry, "uri");
					if (!uri.empty() && !uri.starts_with("data:"))
					{
						addExternal(decodeUri(uri));
					}
				}
			}
		}
	}
	record.dependencies.assign(dependencies.begin(), dependencies.end());
}

}  // namespace asset
