#pragma once


namespace scene {
class Camera;
}  // namespace scene


namespace render {

class ITexture;


struct ScreenSpaceReflectionsInputs
{
	ITexture& scene_color_hdr;
	const ITexture& depth;
	const ITexture& world_normal;
	const ITexture& material;
};


class ScreenSpaceReflectionsPass
{
public:
	// Returns opaque HDR scene color after resolving screen-space specular reflections.
	ITexture& execute(const scene::Camera& camera, const ScreenSpaceReflectionsInputs& inputs);
};

}  // namespace render
