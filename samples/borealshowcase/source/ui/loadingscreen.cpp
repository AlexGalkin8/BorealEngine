#include "loadingscreen.h"

#include <engine/render/ui/rmluibackend.h>
#include <engine/platform/input.h>

#include <algorithm>
#include <charconv>
#include <utility>


namespace showcase {

std::unique_ptr<LoadingScreen> LoadingScreen::create(render::IRenderDevice& render_device, const std::filesystem::path& ui_path)
{
	std::unique_ptr<render::RmlUiBackend> backend = render::RmlUiBackend::create(render_device,
		utility::translateWStringToString((ui_path / L"fonts/SourceSans3-Regular.ttf").wstring()));
	if (!backend || !backend->loadDocument(utility::translateWStringToString((ui_path / L"loading.rml").wstring())))
	{
		return nullptr;
	}

	backend->setVisible(true);
	return std::unique_ptr<LoadingScreen>(new LoadingScreen(std::move(backend)));
}


void LoadingScreen::update(Engine& game)
{
	const platform::IInput& input = *game.getInput();
	const bool loading = game.getLastSceneChangeResult().status == Engine::ESceneChangeStatus::kPending;
	float x = 0.0f;
	float y = 0.0f;
	const bool pointer_available = game.getGamePointerPosition(x, y);
	std::string click;
	if (pointer_available)
	{
		// A complete click can occur between frames. Keep the first action and replay all edges in order.
		for (auto event : input.getLeftMouseButtonEvents())
		{
			game.windowToGamePosition(event.x, event.y);
			auto action = backend_->processPointer(static_cast<int>(event.x), static_cast<int>(event.y), event.down, 0.0f);
			if (click.empty()) click = std::move(action);
		}
	}

	// Reconcile the current state even when a button was released outside the window.
	auto action = backend_->processPointer(pointer_available ? static_cast<int>(x) : -1,
		pointer_available ? static_cast<int>(y) : -1, pointer_available && input.isKeyDown(platform::EKey::kMouseLeft),
		menu_open_ && pointer_available ? input.getMouseWheel() : 0.0f);
	if (click.empty()) click = std::move(action);

	if (loading)
	{
		setMenuOpen(false, game);
	}
	else if (click == "menu-toggle" || input.isKeyPressed(platform::EKey::kF6))
	{
		setMenuOpen(!menu_open_, game);
	}
	else if (menu_open_)
	{
		const std::vector<std::string>& levels = game.getSceneNames();
		if (click == "menu-close")
		{
			setMenuOpen(false, game);
		}
		else if (!levels.empty())
		{
			const size_t previous = selected_level_;
			if (input.isKeyPressed(platform::EKey::kUp))
			{
				selected_level_ = (selected_level_ + levels.size() - 1) % levels.size();
			}
			else if (input.isKeyPressed(platform::EKey::kDown))
			{
				selected_level_ = (selected_level_ + 1) % levels.size();
			}

			constexpr std::string_view kButtonPrefix = "level-options-";
			size_t clicked_level = levels.size();
			if (click.starts_with(kButtonPrefix))
			{
				const char* end = click.data() + click.size();
				const std::from_chars_result parsed = std::from_chars(click.data() + kButtonPrefix.size(), end, clicked_level);
				if (parsed.ec != std::errc{} || parsed.ptr != end)
				{
					clicked_level = levels.size();
				}
			}
			if (clicked_level < levels.size() || input.isKeyPressed(platform::EKey::kReturn))
			{
				const size_t chosen_level = clicked_level < levels.size() ? clicked_level : selected_level_;
				if (chosen_level < levels.size() && levels[chosen_level] != game.getActiveSceneName())
				{
					game.requestSceneChange(levels[chosen_level]);
				}
				setMenuOpen(false, game);
			}
			else if (selected_level_ != previous)
			{
				updateMenuSelection(game);
			}
		}
	}
	game.setGameInputCaptured(menu_open_);
}


void LoadingScreen::draw(const Engine::SceneChangeResult& result, render::ITexture& target, render::EResourceState target_state)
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
		backend_->setElementVisible("loading-panel", loading || failed);
		backend_->setElementVisible("activity", loading);
		backend_->setElementVisible("menu-toggle", !loading);
		last_result_ = result;
	}

	backend_->draw(target, target_state);
}


LoadingScreen::~LoadingScreen() = default;


LoadingScreen::LoadingScreen(std::unique_ptr<render::RmlUiBackend> backend)
	: backend_(std::move(backend))
{}


void LoadingScreen::setMenuOpen(bool open, const Engine& game)
{
	if (menu_open_ == open)
	{
		return;
	}
	menu_open_ = open;
	backend_->setElementVisible("scene-menu", open);
	if (open)
	{
		const std::vector<std::string>& levels = game.getSceneNames();
		const auto active = std::ranges::find(levels, game.getActiveSceneName());
		selected_level_ = active == levels.end() ? 0 : static_cast<size_t>(active - levels.begin());
		updateMenuSelection(game);
	}
}


void LoadingScreen::updateMenuSelection(const Engine& game)
{
	backend_->setMenuButtons("level-options", game.getSceneNames(), selected_level_, game.getActiveSceneName());
}


}  // namespace showcase
