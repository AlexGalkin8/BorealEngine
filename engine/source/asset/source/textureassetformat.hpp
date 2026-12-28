#pragma once

#include "assetfile.hpp"

#include <engine/asset/textureasset.h>


namespace asset::file {

// Keep validation independent of the tracked pixel allocator for registry-only tools.
std::optional<TextureAssetInfo> openTexture(Reader& reader, const std::filesystem::path& path);

}  // namespace asset::file
