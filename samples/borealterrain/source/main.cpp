#include "levelsave.h"
#include "terrainplay.h"

#include <engine/engine.h>
#include <engine/platform/input.h>

#include <cstdlib>
#include <memory>
#include <string>

#include <windows.h>


_Use_decl_annotations_
int WINAPI wWinMain(HINSTANCE /*instance*/, HINSTANCE /*previous_instance*/, LPWSTR /*command_line*/, int /*show_command*/)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	std::unique_ptr<Engine> engine = Engine::create();
	if (!engine)
	{
		return EXIT_FAILURE;
	}

	engine->run([](Engine& game, double dt)
	{
		if (game.getLastSceneChangeResult().status == Engine::ESceneChangeStatus::kPending)
		{
			return;
		}

		static const std::string kSaveAction = "boreal_level_save";
		static const std::string kRestartAction = "boreal_level_restart";
		static const std::string kLoadAction = "boreal_level_load";
		const platform::IInput& input = *game.getInput();
		if (input.isActionPressed(kRestartAction))
		{
			game.requestLevelReset();
		}
		else if (input.isActionPressed(kSaveAction))
		{
			borealterrain::saveLevelState(game.getActiveSceneName(), game.getGameScene());
		}
		else if (input.isActionPressed(kLoadAction))
		{
			borealterrain::loadLevelState(game.getActiveSceneName(), game.getGameScene());
		}
		else
		{
			borealterrain::updateTerrainPlay(game, dt);
		}
	});
	return engine->hasRenderFailure() ? EXIT_FAILURE : EXIT_SUCCESS;
}
