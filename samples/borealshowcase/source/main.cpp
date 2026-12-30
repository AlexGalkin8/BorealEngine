#include "ui/loadingscreen.h"

#include <engine/engine.h>

#include <cstdlib>
#include <memory>

#include <windows.h>


#ifdef WIN32
_Use_decl_annotations_
int WINAPI wWinMain(HINSTANCE /*hInstance*/, HINSTANCE /*hPrevInstance*/, LPWSTR /*pCmdLine*/, int /*nCmdShow*/)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	std::unique_ptr<Engine> engine = Engine::create();
	if (!engine)
	{
		return EXIT_FAILURE;
	}

	const std::filesystem::path ui_path = std::filesystem::path(utility::getExecutableDirectory()) / L"data/ui";
	std::unique_ptr<showcase::LoadingScreen> loading_screen = showcase::LoadingScreen::create(engine->getRenderDevice(), ui_path);
	if (!loading_screen)
	{
		return EXIT_FAILURE;
	}

	engine->run([&loading_screen](Engine& game, double) { loading_screen->update(game); },
		[&loading_screen](const Engine& game, render::ITexture& target, render::EResourceState target_state)
	{
		loading_screen->draw(game.getLastSceneChangeResult(), target, target_state);
	}, Engine::EOverlayTiming::kLatest);
	return engine->hasRenderFailure() ? EXIT_FAILURE : EXIT_SUCCESS;
}
#else
#error "The main() function is not implemented for the current platform."
#endif // WIN32
