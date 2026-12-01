#include "loadingscreen.h"

#include <engine/render/rmluibackend.h>

#include <filesystem>
#include <utility>


namespace showcase {

std::unique_ptr<LoadingScreen> LoadingScreen::create(render::IRenderDevice& render_device)
{
	const std::filesystem::path ui_path = std::filesystem::path(utility::getExecutableDirectory()) / L"data/ui";
	std::unique_ptr<render::RmlUiBackend> backend = render::RmlUiBackend::create(render_device,
		utility::translateWStringToString((ui_path / L"fonts/SourceSans3-Regular.ttf").wstring()));
	if (!backend || !backend->loadDocument(utility::translateWStringToString((ui_path / L"loading.rml").wstring())))
	{
		return nullptr;
	}

	return std::unique_ptr<LoadingScreen>(new LoadingScreen(std::move(backend)));
}


void LoadingScreen::draw(const Engine::SceneChangeResult& result, render::ITexture& target)
{
	if (result.status != last_result_.status || result.scene_name != last_result_.scene_name)
	{
		const bool loading = result.status == Engine::ESceneChangeStatus::kPending;
		const bool failed = result.status == Engine::ESceneChangeStatus::kLoadFailed;
		if (loading || failed)
		{
			backend_->setText("status", loading ? "Loading level" : "Could not load level");
			backend_->setText("level", result.scene_name);
		}
		backend_->setVisible(loading || failed);
		last_result_ = result;
	}

	backend_->draw(target);
}


LoadingScreen::~LoadingScreen() = default;


LoadingScreen::LoadingScreen(std::unique_ptr<render::RmlUiBackend> backend)
	: backend_(std::move(backend))
{}


}  // namespace showcase
