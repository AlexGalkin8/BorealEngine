#pragma once

#include <engine/scene/sceneproducts.h>
#include "../../../third_party/tinygltf/source/json.hpp"


namespace scene {

struct CookedScene
{
	nlohmann::json settings;
	std::map<std::string, asset::LoadedModelData> models;
};

std::optional<CookedScene> readCookedScene(const asset::AssetRegistry& registry, const asset::SceneAsset& product, SceneFiles* files = nullptr);

}  // namespace scene
