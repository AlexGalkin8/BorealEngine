#pragma once

#include "staticmeshdraw.hpp"


namespace scene {
class Camera;
}  // namespace scene


namespace render {

class ITexture;


class ForwardTranslucencyPass
{
public:
	// Composites translucent draws into HDR scene color using opaque depth without writing to it.
	void execute(const StaticMeshDrawList& translucent_draws, const scene::Camera& camera,
		const ITexture& opaque_depth, ITexture& scene_color_hdr);
};

}  // namespace render
