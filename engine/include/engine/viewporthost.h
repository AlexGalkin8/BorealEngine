#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>


namespace platform {
class IWindow;
}


namespace render {
class ITexture;
struct DirectionalShadowVolume;
struct ViewportRenderSettings;
struct ViewportPick;
}


namespace scene {
class Camera;
class Scene;
class Terrain;
}


namespace engine
{

class IViewportHost
{
public:
	struct Size
	{
		uint32_t width = 0;
		uint32_t height = 0;
	};

	enum class EPlayRequest
	{
		kNone,
		kPlay,
		kPlayFullscreen,
		kStop,
		kStopAndKeepTerrain,
	};

	struct Levels
	{
		std::span<const std::string> names;
		std::string_view active;
		std::string_view startup;
		std::string_view data_root;
		std::string_view loading;
		std::string_view load_failed;
	};

	struct Frame
	{
		Size size;
		std::string scene_name;
		std::string startup_scene_name;
		bool refresh_levels = false;
		EPlayRequest play_request = EPlayRequest::kNone;
		bool reload_shaders = false;
	};

	virtual ~IViewportHost() = default;

	virtual bool confirmClose(const scene::Scene& scene, std::string_view level_name) = 0;
	virtual void configureWindow(const platform::IWindow& window) = 0;
	virtual void configureGui(float dpi_scale) = 0;
	virtual Frame beginViewport(bool playing, bool fullscreen, bool can_keep_play_terrain, const Levels& levels, const scene::Scene& scene) = 0;
	virtual void applyPlayTerrain(scene::Scene& scene, std::shared_ptr<const scene::Terrain> terrain) = 0;
	// The texture can be absent while the viewport is hidden or if allocation failed. Returns whether the camera should receive input.
	virtual bool drawViewport(const render::ITexture* texture, scene::Scene& scene, scene::Camera& camera, bool playing) = 0;
	virtual void getGameViewportOrigin(float& x, float& y) const { x = 0.0f; y = 0.0f; }
	// Visible image size in back buffer pixels. An empty size keeps one-to-one mapping.
	virtual Size getGameViewportSize() const { return {}; }
	virtual render::ViewportRenderSettings getViewportRenderSettings() const = 0;
	virtual void applyViewportPick(const render::ViewportPick& pick) = 0;
	virtual void drawShadowCoverage(std::span<const render::DirectionalShadowVolume> volumes, const scene::Camera& camera) = 0;
};

} // namespace engine
