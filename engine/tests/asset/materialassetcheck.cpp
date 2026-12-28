#include <engine/asset/assetmanager.h>
#include <engine/asset/materialasset.h>
#include <engine/core/asset/texturemips.h>

#include <algorithm>
#include <cstdio>
#include <map>
#include <fstream>


namespace {

namespace fs = std::filesystem;
using namespace asset;

bool equalParameters(const LoadedMaterialData& a, const LoadedMaterialData& b)
{
	return a.name == b.name && a.material_index == b.material_index && a.alpha_mode == b.alpha_mode && a.alpha_cutoff == b.alpha_cutoff &&
		a.double_sided == b.double_sided && a.clamp_base_color_u == b.clamp_base_color_u && a.unlit == b.unlit &&
		a.uses_specular_glossiness == b.uses_specular_glossiness && a.normal_scale == b.normal_scale &&
		a.occlusion_strength == b.occlusion_strength && a.metallic_factor == b.metallic_factor && a.roughness_factor == b.roughness_factor &&
		std::ranges::equal(a.specular_factor, b.specular_factor) && std::ranges::equal(a.emissive_factor, b.emissive_factor) &&
		std::ranges::equal(a.base_color_factor, b.base_color_factor);
}


bool check(const fs::path& source, const fs::path& directory, const fs::path& external)
{
	std::string error;
	const auto meta = readAssetMetadata(source, error);
	if (!meta) return false;
	auto model = AssetManager::prepareModel({ meta->guid }, assetPathText(source));
	const auto products = indexModelProducts(model.model);
	const auto usage = getMaterialTextureUsage(model.model->materials, model.textures->size());
	for (size_t i = 0; i < usage.size(); ++i)
	{
		if (!prepareMaterialTexture((*model.textures)[i], usage[i])) return false;
	}

	const auto image = external.empty() ? std::optional<AssetMetadata>{} : readAssetMetadata(external, error);
	if (!external.empty() && !image) return false;
	AssetRegistry registry;
	if (!registry.scan(directory, EScanMode::kReadOnly) || registry.materialProducts().size() != products.materials.size()) return false;
	AssetManager manager(registry);
	std::map<AssetId, AssetHandle<LoadedTextureData>> retained;
	size_t bindings = 0;
	AssetId textured{};
	for (const auto& [id, original] : products.materials)
	{
		const auto loaded = manager.loadMaterialWithTextures(id);
		if (!loaded || !equalParameters(loaded->parameters, *original.data) ||
			manager.loadMaterial(id).data.get() != &loaded->parameters || loaded.data != manager.loadMaterialWithTextures(id).data) return false;
		for (const auto& slot : kMaterialSlots)
		{
			const auto src = original.data.get()->*slot.index;
			const auto dst = loaded->parameters.*slot.index;
			if (src < 0 && dst == -1) continue;
			if (src < 0 || dst < 0 || size_t(dst) >= loaded->textures.size()) return false;
			const auto& texture = loaded->textures[dst];
			const auto& expected = (*model.textures)[src];
			if (!texture || texture.id.guid != (image ? image->guid : meta->guid) || texture->width != expected.width ||
				texture->height != expected.height || manager.loadTexture(texture.id).data != texture.data) return false;
			const auto& a = slot.srgb ? texture->srgb_mips : texture->linear_mips;
			const auto& b = slot.srgb ? expected.srgb_mips : expected.linear_mips;
			if (a.pixels.empty() || a.compression != b.compression || a.pixels != b.pixels) return false;
			if (retained.emplace(texture.id, texture).first->second.data != texture.data) return false;
			textured = id;
			++bindings;
		}
	}

	if (!bindings || (image && (retained.size() != 2 || !manager.loadTexture({ image->guid })))) return false;
	const auto scratch = Guid::generate();
	if (!scratch) return false;
	const auto missing = directory / scratch->toString();
	fs::create_directory(missing);
	const auto copy = missing / "without-textures.bmat";
	fs::copy_file(directory / registry.materialProducts().at(textured), copy);
	AssetRegistry incomplete;
	const bool rejected = !incomplete.scan(missing, EScanMode::kReadOnly) && !incomplete.diagnostics().empty() &&
		!AssetManager(incomplete).loadMaterial(textured);
	std::fstream damaged(copy, std::ios::binary | std::ios::in | std::ios::out);
	damaged.seekg(-1, std::ios::end);
	const int byte = damaged.get();
	damaged.seekp(-1, std::ios::end);
	damaged.put(static_cast<char>(byte ^ 1));
	damaged.close();
	const bool corrupt_rejected = damaged.good() && !readMaterialAsset(copy);
	fs::remove(copy);
	fs::remove(missing);
	if (!rejected || !corrupt_rejected) return false;
	std::printf("Matched %zu materials, %zu bindings, %zu unique textures. Missing dependency rejected.\n",
		products.materials.size(), bindings, retained.size());
	return true;
}

}  // namespace


int wmain(int argc, wchar_t** argv)
{
	if (argc != 3 && argc != 4) return 1;
	return check(argv[1], argv[2], argc == 4 ? fs::path(argv[3]) : fs::path{}) ? 0 : 2;
}
