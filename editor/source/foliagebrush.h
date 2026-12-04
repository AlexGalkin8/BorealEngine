#pragma once

#include <engine/math/vector.h>

#include <memory>
#include <span>


namespace scene {
class Terrain;
struct FoliageLayer;
}


namespace editor {

struct FoliageBrushSettings
{
	float radius = 2.0f;
	float density = 4.0f;
	float scale_variation = 0.25f;
	bool erase = false;
};

struct FoliageBrushSegment
{
	math::Vector2 start;
	math::Vector2 end;
};

std::shared_ptr<const scene::FoliageLayer> applyFoliageBrush(const scene::Terrain& terrain, const scene::FoliageLayer& source,
	std::span<const FoliageBrushSegment> segments, const FoliageBrushSettings& settings);

}  // namespace editor
