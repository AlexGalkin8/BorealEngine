#include "renderview.hpp"

#include "passes/postprocess/antialiasing.hpp"

#include <engine/render/rendersettings.h>


namespace render {

RenderViewFrame RenderView::prepare(const scene::Camera& camera, const RenderSettings& settings, bool use_taa) const
{
	const bool use_jitter = use_taa && settings.passes.postprocess.anti_aliasing.taa_jitter;
	return { camera, previous_view_projection_, use_taa, use_jitter, use_jitter != used_jitter_ };
}


void RenderViewFrame::applyJitter(const AntiAliasing& aa, uint32_t width, uint32_t height)
{
	if (!use_jitter)
	{
		return;
	}

	jitter_pixels = aa.getTaaJitterPixels();
	camera.setProjectionJitter({
		2.0f * jitter_pixels.x / static_cast<float>(width),
		-2.0f * jitter_pixels.y / static_cast<float>(height)
	});
}


void RenderView::endFrame(const RenderViewFrame& frame)
{
	previous_view_projection_ = frame.camera.getViewProjectionMatrix();
	used_jitter_ = frame.use_jitter;
}

}  // namespace render
