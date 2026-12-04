#pragma once

#include <engine/core/utility/profiler.h>
#include <engine/engine.h>
#include <engine/platform/input.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>
#include <engine/scene/terrain.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>


namespace borealterrain {

inline void updateTerrainPlay(Engine& engine, double)
{
	static const std::string kCraterAction = "boreal_terrain_crater";
	if (!engine.getInput()->isActionPressed(kCraterAction))
	{
		return;
	}

	scene::Scene& scene = engine.getGameScene();
	const scene::Terrain* terrain = scene.getTerrain();
	if (!terrain)
	{
		return;
	}

	PROFILE_CPU("Aim and place terrain crater");
	const scene::Camera& camera = scene.getCamera();
	const math::Vector3& origin = camera.getPosition();
	const std::optional<math::Vector3> hit = terrain->raycast(origin, camera.getTarget() - origin);
	if (hit)
	{
		PROFILE_CPU("Apply runtime terrain crater");
		constexpr float kCraterRadius = 5.0f;
		constexpr float kCraterDepth = 1.25f;
		if (std::shared_ptr<const scene::Terrain> changed = terrain->crater({ hit->x, hit->z }, kCraterRadius, kCraterDepth))
		{
			scene.setTerrain(std::move(changed));
		}
	}
}

}  // namespace borealterrain
