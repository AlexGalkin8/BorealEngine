#pragma once

#include <engine/math/vector.h>


namespace scene {

class Terrain;


struct TerrainWalkState
{
	math::Vector3 feet;
	float vertical_speed = 0.0f;
};


// Places the foot point on the terrain at the nearest in-bounds XZ position.
TerrainWalkState placeTerrainWalker(const Terrain& terrain, const math::Vector3& feet);

// The displacement is in world XZ. Ground support uses the same triangles as the terrain mesh.
void moveTerrainWalker(const Terrain& terrain, TerrainWalkState& state, const math::Vector2& displacement, float dt);

}  // namespace scene
