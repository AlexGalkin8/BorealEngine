#include <engine/asset/materialasset.h>

#include "assetfile.hpp"

#include <algorithm>
#include <cmath>
#include <type_traits>


namespace asset {

namespace {

constexpr uint32_t kMaterial = 3;
constexpr uint32_t kSchema = 1;
constexpr size_t kMaxName = 4096;

enum Flags : uint32_t
{
	kClampU = 1,
	kSpecularGlossiness = 2,
	kDoubleSided = 4,
	kUnlit = 8,
};

struct Description
{
	uint32_t material_index;
	uint32_t alpha_mode;
	uint32_t flags;
	float normal_scale;
	float occlusion_strength;
	float roughness;
	float metallic;
	float cutoff;
	float specular[3];
	float emissive[3];
	float base_color[4];
};

static_assert(sizeof(Description) == 72 && std::is_trivially_copyable_v<Description>);
static_assert(sizeof(AssetId) == 20 && std::has_unique_object_representations_v<AssetId>);
static_assert(int(EAlphaMode::kOpaque) == 0 && int(EAlphaMode::kMask) == 1 && int(EAlphaMode::kBlend) == 2);


bool valid(const MaterialAsset& material)
{
	const auto& p = material.parameters;
	const auto finite = [](const auto& values)
	{
		return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
	};
	return material.id.isValid() && material.id.sub_id && p.name.size() <= kMaxName && p.name.find('\0') == std::string::npos &&
		p.alpha_mode <= EAlphaMode::kBlend && std::isfinite(p.normal_scale) && std::isfinite(p.occlusion_strength) &&
		std::isfinite(p.roughness_factor) && std::isfinite(p.metallic_factor) && std::isfinite(p.alpha_cutoff) &&
		finite(p.specular_factor) && finite(p.emissive_factor) && finite(p.base_color_factor) &&
		std::ranges::all_of(material.textures, [&](AssetId id) { return id == AssetId{} || (id.isValid() && id != material.id); });
}

}  // namespace


std::optional<MaterialAsset> readMaterialAsset(const std::filesystem::path& path)
{
	file::Reader reader;
	if (!reader.open(path, kMaterial, kSchema) || reader.version() != 2)
	{
		return {};
	}
	const auto chunks = reader.chunks();
	if (chunks.size() < 2 || chunks.size() > 3 || (chunks.size() == 3 && chunks[2].size > kMaxName))
	{
		return {};
	}
	for (size_t i = 0; i < chunks.size(); ++i)
	{
		if (chunks[i].type != i + 1 || chunks[i].index || chunks[i].flags != file::EChunkFlags::kNone || chunks[i].codec != file::ECodec::kStore)
		{
			return {};
		}
	}

	MaterialAsset material{};
	material.id = reader.id();
	Description desc{};
	if (!reader.read(0, std::as_writable_bytes(std::span(&desc, 1))) || desc.alpha_mode > 2 || desc.flags > 15 ||
		!reader.read(1, std::as_writable_bytes(std::span(material.textures))))
	{
		return {};
	}
	auto& p = material.parameters;
	if (chunks.size() == 3)
	{
		p.name.resize(chunks[2].size);
		if (!reader.read(2, std::as_writable_bytes(std::span(p.name))))
		{
			return {};
		}
	}
	p.material_index = desc.material_index;
	p.alpha_mode = static_cast<EAlphaMode>(desc.alpha_mode);
	p.clamp_base_color_u = (desc.flags & kClampU) != 0;
	p.uses_specular_glossiness = (desc.flags & kSpecularGlossiness) != 0;
	p.double_sided = (desc.flags & kDoubleSided) != 0;
	p.unlit = (desc.flags & kUnlit) != 0;
	p.normal_scale = desc.normal_scale;
	p.occlusion_strength = desc.occlusion_strength;
	p.roughness_factor = desc.roughness;
	p.metallic_factor = desc.metallic;
	p.alpha_cutoff = desc.cutoff;
	std::ranges::copy(desc.specular, p.specular_factor);
	std::ranges::copy(desc.emissive, p.emissive_factor);
	std::ranges::copy(desc.base_color, p.base_color_factor);
	if (!valid(material))
	{
		return {};
	}
	return material;
}


bool writeMaterialAsset(const std::filesystem::path& path, const MaterialAsset& material)
{
	if (_wcsicmp(path.extension().c_str(), L".bmat") != 0 || !valid(material))
	{
		return false;
	}
	const auto& p = material.parameters;
	Description desc{};
	desc.material_index = p.material_index;
	desc.alpha_mode = static_cast<uint32_t>(p.alpha_mode);
	desc.flags = (p.clamp_base_color_u ? kClampU : 0u) | (p.uses_specular_glossiness ? kSpecularGlossiness : 0u) |
		(p.double_sided ? kDoubleSided : 0u) | (p.unlit ? kUnlit : 0u);
	desc.normal_scale = p.normal_scale;
	desc.occlusion_strength = p.occlusion_strength;
	desc.roughness = p.roughness_factor;
	desc.metallic = p.metallic_factor;
	desc.cutoff = p.alpha_cutoff;
	std::ranges::copy(p.specular_factor, desc.specular);
	std::ranges::copy(p.emissive_factor, desc.emissive);
	std::ranges::copy(p.base_color_factor, desc.base_color);

	const file::Block blocks[] = {
		{ 1, 0, std::as_bytes(std::span(&desc, 1)) },
		{ 2, 0, std::as_bytes(std::span(material.textures)) },
		{ 3, 0, std::as_bytes(std::span(p.name)) },
	};
	return file::write(path, material.id, kMaterial, kSchema, std::span(blocks).first(p.name.empty() ? 2 : 3));
}

}  // namespace asset
