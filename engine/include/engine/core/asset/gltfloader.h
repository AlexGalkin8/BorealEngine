#pragma once

#include <engine/core/asset/modelloader.h>


namespace asset {

extern LoadedMeshData loadStaticMeshFromGltf(const std::string& file_path);
extern LoadedMeshData loadStaticMeshPrimitiveFromGltf(const std::string& file_path, uint32_t mesh_index, uint32_t primitive_index);
extern LoadedModelData loadModelFromGltf(const std::string& file_path);
extern LoadedModelData loadMaterialsFromGltf(const std::string& file_path);

}  // namespace asset
