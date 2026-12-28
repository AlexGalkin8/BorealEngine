#pragma once

#include <engine/asset/assetmanager.h>
#include <engine/asset/compression.h>


bool cookMaterials(const std::filesystem::path& source, const std::filesystem::path& output, asset::ECompressionPolicy policy,
	asset::ModelImport& imported, const asset::ModelProducts& products, bool local_textures = false);
