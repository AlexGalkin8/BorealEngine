#pragma once

#include <engine/asset/assetregistry.h>


namespace asset {

void collectDependencies(const AssetRegistry& registry, AssetRecord& record, std::vector<std::string>& diagnostics);

}  // namespace asset
