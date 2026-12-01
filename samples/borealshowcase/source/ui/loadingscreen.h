#pragma once

#include <engine/engine.h>

#include <filesystem>
#include <memory>


namespace render {
class RmlUiBackend;
}  // namespace render


namespace showcase {

class LoadingScreen
{
public:
	static std::unique_ptr<LoadingScreen> create(render::IRenderDevice& render_device, const std::filesystem::path& ui_path);

	void draw(const Engine::SceneChangeResult& result, render::ITexture& target, render::EResourceState target_state);

	~LoadingScreen();

private:
	explicit LoadingScreen(std::unique_ptr<render::RmlUiBackend> backend);

private:
	std::unique_ptr<render::RmlUiBackend> backend_;
	Engine::SceneChangeResult last_result_;
};

}  // namespace showcase
