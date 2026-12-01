#pragma once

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
std::vector<uint8_t> packTexturePixels(const LoadedTextureData& texture);
void appendTextureMips(std::vector<uint8_t>& pixels, uint32_t width, uint32_t height, bool srgb);

}  // namespace asset
