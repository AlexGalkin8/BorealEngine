#pragma once

#include <engine/core/asset/assetallocator.h>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>


namespace asset {

struct LoadedMaterialData;
struct LoadedTextureData;

inline constexpr std::string_view kPackagedTextureDirectory = "cooked-textures";

enum class ETexturePreparation
{
	kRuntime,
	kCook,
};

struct MaterialTextureUsage
{
	bool usesLinear() const { return normal || metallic_roughness || occlusion; }

	bool srgb = false;
	bool color_alpha = false;
	bool preserve_alpha_mask = false;
	bool normal = false;
	bool metallic_roughness = false;
	bool occlusion = false;
};


std::vector<MaterialTextureUsage> getMaterialTextureUsage(std::span<const LoadedMaterialData> materials, size_t texture_count);
TexturePixels packTexturePixels(const LoadedTextureData& texture);
void appendTextureMips(TexturePixels& pixels, uint32_t width, uint32_t height, bool srgb);
bool prepareMaterialTexture(LoadedTextureData& texture, MaterialTextureUsage usage, const std::filesystem::path& package_root = {},
	ETexturePreparation preparation = ETexturePreparation::kRuntime);

}  // namespace asset
