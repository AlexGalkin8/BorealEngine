#pragma once

#include <engine/scene/camera.h>

#include <cstdint>


namespace render {

class AntiAliasing;
struct RenderSettings;


struct RenderViewFrame
{
	scene::Camera camera;
	const math::Matrix4x4& previous_view_projection;
	bool use_taa;
	bool use_jitter;
	bool reset_motion;
	math::Vector2 jitter_pixels{};

	// Sample only after scene changes have invalidated the TAA history.
	void applyJitter(const AntiAliasing& aa, uint32_t width, uint32_t height);
};


class RenderView final
{
public:
	RenderViewFrame prepare(const scene::Camera& camera, const RenderSettings& settings, bool use_taa) const;
	void endFrame(const RenderViewFrame& frame);

private:
	math::Matrix4x4 previous_view_projection_{};
	bool used_jitter_ = false;
};

}  // namespace render
