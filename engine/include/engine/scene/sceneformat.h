#pragma once

#include <engine/asset/assetid.h>
#include <engine/core/utility/buildinfo.h>
#include <engine/scene/terrain.h>

#include <cstdint>
#include <format>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>


namespace scene {

inline constexpr uint32_t kSceneFormatVersion = 1;


template<typename Json>
std::string getModelFormatError(const Json& model, size_t index)
{
	if (!model.is_object()) return std::format("Expected an object in models[{}].", index);
	if (model.contains("batch_slot")) return std::format("Reserved batch_slot in models[{}].", index);

	const auto mesh = model.find("mesh_id");
	const auto material = model.find("material_id");
	if (const auto role = model.find("render_role"); role != model.end())
	{
		if (mesh == model.end() || (*role != "surface" && *role != "mesh_decal"))
			return std::format("Invalid mesh render_role in models[{}].", index);
	}
	if (mesh == model.end() && material == model.end()) return {};

	// A single mesh requires a material binding. Zero means no material.
	const auto valid_id = [&model](const auto& field)
	{
		return field != model.end() && field->is_number_unsigned() &&
			field->template get<uint64_t>() <= (std::numeric_limits<uint32_t>::max)();
	};
	if (!valid_id(mesh) || *mesh == 0) return std::format("Missing or invalid mesh_id in models[{}].", index);
	if (!valid_id(material)) return std::format("Missing or invalid material_id in models[{}].", index);
	return {};
}


// Legacy records omit both IDs. Once saved, the pair must remain unambiguous
// even when a light or a mesh changes its name or its position in an array.
template<typename Json>
std::string getIdentityError(const Json& document)
{
	std::set<asset::Guid> objects;
	std::set<asset::Guid> components;
	std::set<asset::Guid> mesh_owners;
	std::map<asset::Guid, asset::Guid> parents;
	const auto groups = document.find("transform_groups");
	if (groups != document.end())
	{
		if (!groups->is_array()) return "Expected an array of transform groups.";
		for (const auto& group : *groups)
		{
			const auto id = group.find("object_id");
			if (id == group.end() || !id->is_string()) return "Missing transform group ID.";
			const auto guid = asset::Guid::parse(id->template get_ref<const std::string&>());
			if (!guid || !objects.insert(*guid).second) return "Invalid or duplicate transform group ID.";
			asset::Guid parent_id;
			const auto parent = group.find("parent_id");
			if (parent != group.end())
			{
				if (!parent->is_string()) return "Invalid group parent ID.";
				const auto parsed = asset::Guid::parse(parent->template get_ref<const std::string&>());
				if (!parsed) return "Invalid group parent ID.";
				parent_id = *parsed;
			}
			parents.emplace(*guid, parent_id);
		}
		for (const auto& [id, parent] : parents)
		{
			auto ancestor = parent;
			size_t depth = 0;
			while (ancestor.isValid())
			{
				const auto next = parents.find(ancestor);
				if (next == parents.end()) return "Missing transform group parent.";
				if (ancestor == id || ++depth > parents.size()) return "Cycle in transform groups.";
				ancestor = next->second;
			}
		}
	}
	for (const char* group : { "models", "point_lights", "area_lights" })
	{
		const auto entries = document.find(group);
		if (entries == document.end()) continue;
		const bool models = std::string_view(group) == "models";
		if (models && !entries->is_array()) return "Expected an array of models.";
		if (!entries->is_array()) continue;
		std::set<asset::Guid> attached;
		size_t index = 0;
		for (const auto& entry : *entries)
		{
			const size_t current = index++;
			if (models)
			{
				const std::string error = getModelFormatError(entry, current);
				if (!error.empty()) return error;
			}
			const auto owner = entry.find("owner_id");
			if (owner != entry.end())
			{
				if (models || !owner->is_string() || entry.contains("parent_id") || entry.contains("object_id"))
					return "Invalid light component owner.";
				const auto guid = asset::Guid::parse(owner->template get_ref<const std::string&>());
				if (!guid || !mesh_owners.contains(*guid) || !attached.insert(*guid).second)
					return "Missing mesh owner or duplicate light type.";
			}
			const auto parent = entry.find("parent_id");
			if (parent != entry.end())
			{
				if (!parent->is_string()) return "Invalid leaf parent.";
				const auto id = asset::Guid::parse(parent->template get_ref<const std::string&>());
				if (!id || !parents.contains(*id)) return "Missing leaf parent.";
			}
			else if (owner == entry.end() && !entry.contains("object_id") && !entry.contains("component_id")) continue;
			for (const char* field : { "object_id", "component_id" })
			{
				if (owner != entry.end() && std::string_view(field) == "object_id") continue;
				const auto value = entry.find(field);
				if (value == entry.end() || !value->is_string())
					return std::format("Missing or invalid {} in {}[{}].", field, group, current);
				const auto id = asset::Guid::parse(value->template get_ref<const std::string&>());
				if (!id) return std::format("Invalid {} in {}[{}].", field, group, current);
				if (models && std::string_view(field) == "object_id") mesh_owners.insert(*id);
				auto& seen = std::string_view(field) == "object_id" ? objects : components;
				if (!seen.insert(*id).second)
					return std::format("Duplicate {} {} in {}[{}].", field, id->toString(), group, current);
			}
		}
	}
	return {};
}


// Both the runtime JSON reader and the editor's order-preserving writer use this check.
template<typename Json>
std::string getSceneFormatError(const Json& document)
{
	if (!document.is_object())
	{
		return "Expected a scene JSON object.";
	}

	if (auto error = getIdentityError(document); !error.empty()) return error;

	// Terrain has its own schema, including in scenes that predate format_version.
	const auto terrain = document.find("terrain");
	if (terrain != document.end())
	{
		const auto schema = terrain->find("version");
		if (schema == terrain->end() || !schema->is_number_unsigned() ||
			(*schema != Terrain::kFlatFileVersion && *schema != Terrain::kFileVersion && *schema != Terrain::kCoverageFileVersion))
		{
			return "Missing, invalid or unsupported terrain version.";
		}
	}

	const auto version = document.find("format_version");
	const auto writer = document.find("engine_version");
	if (version == document.end())
	{
		// Legacy scenes have neither field and already use the format 1 payload.
		return writer == document.end() ? "" : "Missing scene format_version.";
	}
	if (!version->is_number_unsigned() || *version == 0)
	{
		return "Scene format_version must be a positive integer.";
	}
	if (*version != kSceneFormatVersion)
	{
		return std::format("Unsupported scene format {}. This engine supports format {}.", version->dump(), kSceneFormatVersion);
	}
	if (writer != document.end() && (!writer->is_string() || writer->template get_ref<const std::string&>().empty()))
	{
		return "Scene engine_version must be a non-empty string.";
	}
	return {};
}


template<typename Json>
void stampSceneVersion(Json& document)
{
	document["format_version"] = kSceneFormatVersion;
	document["engine_version"] = core::getEngineVersion().text;
}

}  // namespace scene
