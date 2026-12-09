#pragma once

#include <engine/core/asset/assetallocator.h>

#include <cstdint>
#include <span>
#include <vector>


namespace asset {

struct LoadedMaterialData;
struct LoadedTextureData;


struct MaterialTextureUsage
{
	bool srgb = false;
	bool linear = false;
};


std::vector<MaterialTextureUsage> getMaterialTextureUsage(std::span<const LoadedMaterialData> materials, size_t texture_count);
TexturePixels packTexturePixels(const LoadedTextureData& texture);
void appendTextureMips(TexturePixels& pixels, uint32_t width, uint32_t height, bool srgb);

}  // namespace asset
