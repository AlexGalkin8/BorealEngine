#pragma once

#include "frameresources.hpp"
#include "renderscene.hpp"
#include "renderview.hpp"

#include <engine/render/rendersettings.h>


namespace render {

class DepthPyramids;


// Borrowed for one render call, after motion resets and projection jitter.
// Pass outputs travel separately so later stages only see completed work.
struct FrameContext
{
	const scene::Scene& scene;
	const RenderViewFrame& view;
	const RenderSceneFrame& prepared;
	const RenderSettings& settings;
	const FrameResources& resources;
	DepthPyramids& depth_pyramids;
	GBufferTargets gbuffer = resources.getGBuffer();
#ifndef BOREAL_DEPLOY
	bool preview_sky = false;
	bool trace_stats = false;
	bool traversal_stats = false;
#endif
};

}  // namespace render
