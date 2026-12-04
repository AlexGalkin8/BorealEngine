#include <engine/scene/fpscamera.h>
#include <engine/core/utility/assert.h>

#include <algorithm>
#include <cmath>


namespace scene {
namespace {

const math::Vector3 kEyeOffset(0.0f, 1.7f, 0.0f);

}  // namespace


FpsCamera::FpsCamera(const platform::IInput& input)
	: Camera()
	, input_(input)
	, move_speed_(input.getFpsCameraSettings().move_speed)
{
	if (!std::isfinite(move_speed_) || move_speed_ < 0.0f)
	{
		move_speed_ = platform::FpsCameraSettings{}.move_speed;
	}
}


void FpsCamera::setMoveSpeed(float move_speed)
{
	ASSERT_MSG_RETURN_VOID(std::isfinite(move_speed) && move_speed >= 0.0f, "Camera movement speed must be finite and non-negative");
	move_speed_ = move_speed;
}


void FpsCamera::placeOnTerrain(const Terrain& terrain, bool keep_height)
{
	const math::Vector3 feet = getPosition() - kEyeOffset;
	walker_ = placeTerrainWalker(terrain, feet);
	if (keep_height)
	{
		walker_.feet.y = std::max(walker_.feet.y, feet.y);
	}
	terrain_walk_initialized_ = true;
	updateGroundedPose();
}


void FpsCamera::updateGrounded(double dt, const Terrain& terrain)
{
	if (!terrain_walk_initialized_ || getPosition() != walker_.feet + kEyeOffset)
	{
		placeOnTerrain(terrain);
	}
	updateLook();

	math::Vector2 input = getHorizontalInput();
	if (input.lengthSq() > 1.0f)
	{
		input = input.normalize();
	}
	const math::Vector3 view_direction = getTarget() - getPosition();
	const math::Vector2 heading(view_direction.x, view_direction.z);
	const math::Vector2 forward = heading.lengthSq() > 0.0f ? heading.normalize() : math::Vector2(0.0f, 1.0f);
	const math::Vector2 right(forward.y, -forward.x);
	const math::Vector2 displacement = (right * input.x + forward * input.y) * getMovementDistance(dt);
	moveTerrainWalker(terrain, walker_, displacement, static_cast<float>(dt));
	updateGroundedPose();
}


void FpsCamera::update(double dt)
{
	terrain_walk_initialized_ = false;
	updateLook();

	const float distance = getMovementDistance(dt);
	const math::Vector2 horizontal = getHorizontalInput() * distance;
	const float up = distance * (static_cast<float>(input_.isActionDown("move_up")) - static_cast<float>(input_.isActionDown("move_down")));
	if (horizontal.x != 0.0f || horizontal.y != 0.0f || up != 0.0f)
	{
		move(horizontal.y, horizontal.x, up);
	}
}


void FpsCamera::updateLook()
{
	float dx = 0.0f;
	float dy = 0.0f;
	input_.getMouseDelta(dx, dy);

	if (dx != 0.0f || dy != 0.0f)
	{
		const float sensitivity = input_.getFpsCameraSettings().mouse_sensitivity;
		rotate(dx * sensitivity, dy * sensitivity);
	}
}


float FpsCamera::getMovementDistance(double dt) const
{
	const platform::FpsCameraSettings& settings = input_.getFpsCameraSettings();
	return move_speed_ * (input_.isActionDown("sprint") ? settings.sprint_multiplier : 1.0f) * static_cast<float>(dt);
}


math::Vector2 FpsCamera::getHorizontalInput() const
{
	return {
		static_cast<float>(input_.isActionDown("move_right")) - static_cast<float>(input_.isActionDown("move_left")),
		static_cast<float>(input_.isActionDown("move_forward")) - static_cast<float>(input_.isActionDown("move_backward"))
	};
}


void FpsCamera::updateGroundedPose()
{
	const math::Vector3 eye = walker_.feet + kEyeOffset;
	if (eye != getPosition())
	{
		setLookAt(eye, getTarget() + (eye - getPosition()), getUp());
	}
}

}  // namespace scene
