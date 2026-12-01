#pragma once

#include <engine/engine.h>
#include <engine/platform/input.h>

#include <algorithm>


namespace showcase {

inline void updateGame(Engine& game, double)
{
	if (!game.getInput()->isKeyPressed(platform::EKey::kF6))
	{
		return;
	}
	static constexpr std::string_view kTransitionScenes[] = { "village_street", "test_pbr_material", "motion_vectors" };
	const std::vector<std::string>& scenes = game.getSceneNames();
	const std::string_view active = game.getActiveSceneName();
	const Engine::SceneChangeResult& transition = game.getLastSceneChangeResult();
	if (transition.status == Engine::ESceneChangeStatus::kPending)
	{
		return;
	}
	for (std::string_view scene : kTransitionScenes)
	{
		if (scene != active && std::ranges::find(scenes, scene) != scenes.end())
		{
			game.requestSceneChange(scene);
			break;
		}
	}
}


}  // namespace showcase
