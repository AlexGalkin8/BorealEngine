#pragma once

#include <engine/math/vector.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>


namespace scene {

class StaticMeshActor;

inline constexpr size_t kMaxFoliageInstances = 65536;

struct FoliageInstance
{
	// X and Z in world space. The terrain supplies elevation at render time.
	math::Vector2 position;
	float scale = 1.0f;
	float yaw_radians = 0.0f;
};

struct FoliageLayer
{
	std::string model_path;
	std::shared_ptr<StaticMeshActor> model;
	std::vector<FoliageInstance> instances;
};

}  // namespace scene
