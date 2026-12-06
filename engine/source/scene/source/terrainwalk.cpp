#include <engine/scene/terrainwalk.h>

#include <engine/core/utility/profiler.h>
#include <engine/scene/terrain.h>

#include <algorithm>
#include <cmath>


namespace scene {
namespace {

constexpr float kHorizontalStep = Terrain::kCellSize * 0.5f;
constexpr float kTimeStep = 1.0f / 60.0f;
constexpr float kGravity = 9.81f;
constexpr float kSlopeLimit = 1.0f;
constexpr float kContactTolerance = 0.0001f;


math::Vector2 clampToTerrain(const math::Vector2& position, float half_extent)
{
	return { std::clamp(position.x, -half_extent, half_extent), std::clamp(position.y, -half_extent, half_extent) };
}

}  // namespace


TerrainWalkState placeTerrainWalker(const Terrain& terrain, const math::Vector3& feet)
{
	const math::Vector2 start{ std::isfinite(feet.x) ? feet.x : 0.0f, std::isfinite(feet.z) ? feet.z : 0.0f };
	const math::Vector2 position = clampToTerrain(start, terrain.getSizeMeters() * 0.5f);
	return { { position.x, *terrain.getSurfaceHeight(position.x, position.y), position.y } };
}


void moveTerrainWalker(const Terrain& terrain, TerrainWalkState& state, const math::Vector2& displacement, float dt)
{
	PROFILE_CPU("Terrain ground contact");
	if (!std::isfinite(dt) || dt <= 0.0f || !std::isfinite(displacement.x) || !std::isfinite(displacement.y))
	{
		return;
	}

	const float half_extent = terrain.getSizeMeters() * 0.5f;
	const math::Vector2 start{ std::isfinite(state.feet.x) ? state.feet.x : 0.0f, std::isfinite(state.feet.z) ? state.feet.z : 0.0f };
	const math::Vector2 position = clampToTerrain(start, half_extent);
	// A replacement terrain can have smaller bounds than the previous surface.
	state.feet.x = position.x;
	state.feet.z = position.y;
	const math::Vector2 travel = clampToTerrain(position + displacement, half_extent) - position;
	const float travel_length = travel.length();
	const int spatial_steps = static_cast<int>(std::ceil(travel_length / kHorizontalStep));
	const int time_steps = static_cast<int>(std::ceil(std::min(dt / kTimeStep, 120.0f)));
	const int step_count = std::max({ 1, spatial_steps, time_steps });
	const float step_dt = dt / static_cast<float>(step_count);
	const math::Vector2 step = travel / static_cast<float>(step_count);

	float floor = *terrain.getSurfaceHeight(position.x, position.y);
	for (int index = 0; index < step_count; ++index)
	{
		if (state.feet.y <= floor)
		{
			state.feet.y = floor;
			state.vertical_speed = 0.0f;
		}

		const math::Vector2 current{ state.feet.x, state.feet.z };
		const math::Vector2 next = clampToTerrain(current + step, half_extent);
		const float next_floor = *terrain.getSurfaceHeight(next.x, next.y);
		const float slope_rise = next_floor - floor;
		const float slope_limit = (next - current).length() * kSlopeLimit + kContactTolerance;
		if (next_floor <= state.feet.y || slope_rise <= slope_limit)
		{
			// Follow a gentle slope in contact; a steep drop leaves the support point airborne.
			if (state.feet.y == floor && slope_rise >= -slope_limit)
			{
				state.feet.y = next_floor;
			}
			state.feet.x = next.x;
			state.feet.z = next.y;
			floor = next_floor;
		}

		const double velocity = static_cast<double>(state.vertical_speed);
		const double next_height = state.feet.y + (velocity - kGravity * 0.5 * step_dt) * step_dt;
		if (next_height <= floor)
		{
			state.feet.y = floor;
			state.vertical_speed = 0.0f;
		}
		else
		{
			state.feet.y = static_cast<float>(next_height);
			state.vertical_speed -= kGravity * step_dt;
		}
	}
}

}  // namespace scene
