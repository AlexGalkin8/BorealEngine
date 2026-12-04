#include "foliagebrush.h"

#include <engine/math/math_utils.h>
#include <engine/scene/foliage.h>
#include <engine/scene/terrain.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <unordered_set>


namespace editor {
namespace {

float distanceSquaredToSegment(const math::Vector2& position, const FoliageBrushSegment& segment)
{
	const math::Vector2 offset = position - segment.start;
	const math::Vector2 direction = segment.end - segment.start;
	const float length_squared = direction.dot(direction);
	const float t = length_squared > 0.0f ? std::clamp(offset.dot(direction) / length_squared, 0.0f, 1.0f) : 0.0f;
	return (offset - direction * t).lengthSq();
}


float randomFraction(uint32_t seed)
{
	seed ^= seed >> 16;
	seed *= 0x7feb352du;
	seed ^= seed >> 15;
	seed *= 0x846ca68bu;
	seed ^= seed >> 16;
	return static_cast<float>(seed >> 8) / 16777216.0f;
}


uint64_t getPositionKey(const math::Vector2& position)
{
	return (static_cast<uint64_t>(std::bit_cast<uint32_t>(position.x)) << 32) | std::bit_cast<uint32_t>(position.y);
}

}  // namespace


std::shared_ptr<const scene::FoliageLayer> applyFoliageBrush(const scene::Terrain& terrain, const scene::FoliageLayer& source,
	std::span<const FoliageBrushSegment> segments, const FoliageBrushSettings& settings)
{
	if (segments.empty() || !std::isfinite(settings.radius) || settings.radius <= 0.0f ||
		(!settings.erase && (!std::isfinite(settings.density) || !std::isfinite(settings.scale_variation))))
	{
		return {};
	}
	const float radius = settings.radius;
	const float radius_squared = radius * radius;
	std::shared_ptr<scene::FoliageLayer> result = std::make_shared<scene::FoliageLayer>(source);
	if (settings.erase)
	{
		const size_t removed = std::erase_if(result->instances, [&](const scene::FoliageInstance& instance)
		{
			return std::any_of(segments.begin(), segments.end(), [&](const FoliageBrushSegment& segment)
			{
				return distanceSquaredToSegment(instance.position, segment) <= radius_squared;
			});
		});
		return removed > 0 ? result : nullptr;
	}

	constexpr float kCellSize = scene::Terrain::kCellSize;
	const int half_cells = static_cast<int>(terrain.getCellsPerAxis() / 2);
	const auto to_cell = [half_cells](float coordinate)
	{
		return std::clamp(static_cast<int>(std::floor(coordinate / kCellSize)), -half_cells, half_cells - 1);
	};
	const float density = std::clamp(settings.density * kCellSize * kCellSize, 0.0f, 1.0f);
	const float scale_variation = std::clamp(settings.scale_variation, 0.0f, 0.9f);
	std::unordered_set<uint64_t> occupied;
	occupied.reserve(result->instances.size());
	for (const scene::FoliageInstance& instance : result->instances)
	{
		occupied.insert(getPositionKey(instance.position));
	}

	// World-anchored candidates keep spacing consistent across repeated strokes and changes in terrain size.
	for (const FoliageBrushSegment& segment : segments)
	{
		const int min_x = to_cell(std::min(segment.start.x, segment.end.x) - radius);
		const int max_x = to_cell(std::max(segment.start.x, segment.end.x) + radius);
		const int min_z = to_cell(std::min(segment.start.y, segment.end.y) - radius);
		const int max_z = to_cell(std::max(segment.start.y, segment.end.y) + radius);
		for (int z = min_z; z <= max_z; ++z)
		{
			for (int x = min_x; x <= max_x; ++x)
			{
				if (result->instances.size() >= scene::kMaxFoliageInstances)
				{
					return result->instances.size() != source.instances.size() ? result : nullptr;
				}
				const uint32_t seed = static_cast<uint32_t>(x) * 0x9e3779b9u ^ static_cast<uint32_t>(z) * 0x85ebca6bu;
				const math::Vector2 position((x + randomFraction(seed ^ 1u)) * kCellSize, (z + randomFraction(seed ^ 2u)) * kCellSize);
				const float sample = randomFraction(seed ^ 3u);
				if (sample < density && distanceSquaredToSegment(position, segment) <= radius_squared &&
					sample < density * terrain.sampleCover(position.x, position.y) &&
					occupied.insert(getPositionKey(position)).second)
				{
					result->instances.push_back({ position, 1.0f + (2.0f * randomFraction(seed ^ 4u) - 1.0f) * scale_variation,
						randomFraction(seed ^ 5u) * math::constants::kTwoPi });
				}
			}
		}
	}
	return result->instances.size() != source.instances.size() ? result : nullptr;
}

}  // namespace editor
