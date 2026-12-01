#include "ui/loadingscreen.h"

#include <engine/engine.h>
#include <engine/platform/input.h>

#include <algorithm>
#include <cstdlib>
#include <memory>

#include <windows.h>


#ifdef WIN32
static void updateShowcase(Engine& game, double)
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


_Use_decl_annotations_
int WINAPI wWinMain(HINSTANCE /*hInstance*/, HINSTANCE /*hPrevInstance*/, LPWSTR /*pCmdLine*/, int /*nCmdShow*/)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	std::unique_ptr<Engine> engine = Engine::create();
	if (!engine)
	{
		return EXIT_FAILURE;
	}

	std::unique_ptr<showcase::LoadingScreen> loading_screen = showcase::LoadingScreen::create(engine->getRenderDevice());
	if (!loading_screen)
	{
		return EXIT_FAILURE;
	}

	engine->run(updateShowcase, [&loading_screen](const Engine& game, render::ITexture& target)
	{
		loading_screen->draw(game.getLastSceneChangeResult(), target);
	});
	return EXIT_SUCCESS;
}
#else
#error "The main() function is not implemented for the current platform."
#endif // WIN32
