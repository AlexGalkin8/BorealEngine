#include "materialcooker.hpp"

#include <engine/asset/materialasset.h>
#include <engine/asset/textureasset.h>
#include <engine/core/asset/texturemips.h>

#include <algorithm>
#include <cstdio>
#include <format>
#include <set>


namespace {

namespace fs = std::filesystem;
using namespace asset;

struct Views
{
	AssetId srgb;
	AssetId linear;
};


std::optional<AssetId> textureSource(const fs::path& source, Guid model, const LoadedTextureData& texture)
{
	const auto& uri = texture.uri;
	if (uri.empty() || uri.starts_with("*") || uri.starts_with("data:"))
	{
		// Embedded images have no sidecar. Scope the slot to this revision of the model.
		return AssetId{ model, texture.texture_index + 1 };
	}
	const auto relative = assetPath(uri);
	auto path = source.parent_path() / relative;
	std::error_code ec;
	if (!fs::is_regular_file(path, ec) && relative.has_parent_path())
	{
		path = source.parent_path() / relative.filename();
	}
	std::string error;
	const auto metadata = getOrCreateAssetMetadata(path, EAssetType::kTexture, error);
	if (!metadata || metadata->type != EAssetType::kTexture)
	{
		std::fprintf(stderr, "Invalid texture metadata for '%s': %s\n", uri.c_str(), error.c_str());
		return {};
	}
	return AssetId{ metadata->guid };
}


bool cookViews(const fs::path& output, AssetId source, LoadedTextureData& texture, MaterialTextureUsage usage,
	ECompressionPolicy policy, Views& views, std::set<AssetId>& written)
{
	if (!prepareMaterialTexture(texture, usage)) return false;
	const auto save = [&](bool srgb, AssetId& id)
	{
		// Reserve six bits for the preparation variant. A plain external color keeps its source GUID.
		const uint32_t variant = srgb ? (usage.color_alpha ? 1u : 0u) | (usage.preserve_alpha_mask ? 2u : 0u) :
			4u | (usage.normal ? 8u : 0u) | (usage.metallic_roughness ? 16u : 0u) | (usage.occlusion ? 32u : 0u);
		if (source.sub_id > 0x00ffffffu) return false;
		id = { source.guid, (source.sub_id ? 0x80000000u | (source.sub_id << 6) : 0u) | variant };
		if (!written.insert(id).second) return false;
		LoadedTextureData view;
		view.width = texture.width;
		view.height = texture.height;
		view.component_count = texture.component_count;
		if (srgb) view.srgb_mips = std::move(texture.srgb_mips);
		else view.linear_mips = std::move(texture.linear_mips);
		const auto path = output / std::format("{}-{:08x}.btex", id.guid.toString(), id.sub_id);
		return writeTextureAsset(path, id, view, { policy, {} });
	};
	return (!usage.srgb || save(true, views.srgb)) && (!usage.usesLinear() || save(false, views.linear));
}

}  // namespace


bool cookMaterials(const fs::path& source, const fs::path& output, ECompressionPolicy policy,
	ModelImport& imported, const ModelProducts& products, bool local_textures)
{
	const auto& model = *imported.model.data;
	std::set<uint32_t> slots;
	std::set<AssetId> ids;
	for (const auto& [id, material] : products.materials)
	{
		slots.insert(material->material_index);
		ids.insert(id);
	}
	for (const auto& [id, mesh] : products.meshes) ids.insert(id);
	for (const auto& primitive : model.primitives)
	{
		if (primitive.material_index >= 0 && !slots.contains(static_cast<uint32_t>(primitive.material_index)))
		{
			std::fprintf(stderr, "No unique material name for slot %d.\n", primitive.material_index);
			return false;
		}
	}
	if (products.materials.empty() || !imported.textures) return false;

	auto& textures = *imported.textures;
	const auto usage = getMaterialTextureUsage(model.materials, textures.size());
	std::vector<Views> views(textures.size());
	const auto before = ids.size();
	for (size_t i = 0; i < textures.size(); ++i)
	{
		if (!usage[i].srgb && !usage[i].usesLinear()) continue;
		const auto origin = local_textures ? std::optional<AssetId>({ imported.model.id.guid, static_cast<uint32_t>(i + 1) }) :
			textureSource(source, imported.model.id.guid, textures[i]);
		if (!origin || !cookViews(output, *origin, textures[i], usage[i], policy, views[i], ids))
		{
			std::fprintf(stderr, "Failed to cook texture %zu.\n", i);
			return false;
		}
	}
	for (const auto& [id, material] : products.materials)
	{
		MaterialAsset product{ id, *material.data };
		for (size_t i = 0; i < std::size(kMaterialSlots); ++i)
		{
			const auto slot = kMaterialSlots[i];
			const int32_t index = product.parameters.*slot.index;
			if (index == -1) continue;
			if (index < 0 || static_cast<size_t>(index) >= views.size()) return false;
			product.textures[i] = slot.srgb ? views[index].srgb : views[index].linear;
			if (!product.textures[i].isValid()) return false;
		}
		const auto path = output / std::format("{}-{:08x}.bmat", id.guid.toString(), id.sub_id);
		if (!writeMaterialAsset(path, product)) return false;
	}
	std::printf("Cooked %zu materials and %zu texture views.\n", products.materials.size(), ids.size() - before);
	return true;
}
