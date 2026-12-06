#pragma once

#include <engine/core/asset/assetallocator.h>

#include <cstdint>
#include <vector>


namespace asset {

struct LoadedModelData;
struct LoadedTextureData;


struct MaterialTextureUsage
{
	bool srgb = false;
	bool linear = false;
};


std::vector<MaterialTextureUsage> getMaterialTextureUsage(const LoadedModelData& model);
TexturePixels packTexturePixels(const LoadedTextureData& texture);
void appendTextureMips(TexturePixels& pixels, uint32_t width, uint32_t height, bool srgb);

}  // namespace asset
