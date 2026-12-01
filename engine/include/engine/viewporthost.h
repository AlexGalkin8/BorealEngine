#pragma once

#include <cstdint>


namespace render {
class ITexture;
}


namespace scene {
class Camera;
class Scene;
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

	virtual ~IViewportHost() = default;

	virtual void configureGui(float dpi_scale) = 0;
	virtual Size beginViewport() = 0;
	// The texture can be absent while the viewport is hidden or if allocation failed. Returns whether the camera should receive input.
	virtual bool drawViewport(const render::ITexture* texture, scene::Scene& scene, const scene::Camera& camera) = 0;
};

} // namespace engine
