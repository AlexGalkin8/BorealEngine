#pragma once

#include <engine/asset/sceneasset.h>


bool cookMeshes(const std::filesystem::path& output, asset::ECompressionPolicy policy, const asset::ModelImport& imported,
	const asset::ModelProducts& products);
bool cookSceneAsset(const std::filesystem::path& root, const std::filesystem::path& name, const std::filesystem::path& output);
