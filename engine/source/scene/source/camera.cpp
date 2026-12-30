#include "camera.h"

#include <engine/core/utility/log.h>
#include <engine/math/projection.h>
#include <engine/math/math_utils.h>
#include <engine/math/quaternion.h>

#include <cmath>


namespace scene {

Camera::Camera()
	: eye_(0.0f, 0.0f, -5.0f)
	, target_(0.0f, 0.0f, 0.0f)
	, up_(0.0f, 1.0f, 0.0f)
	, yaw_(0.0f)
	, pitch_(0.0f)
	, fovYRadians_(math::radians(90.0f))
	, aspect_(16.0f / 9.0f)
	, zNear_(0.1f)
	, zFar_(1000.0f)
	, view_(math::Matrix4x4::identity())
	, projection_(math::Matrix4x4::identity())
	, viewProjection_(math::Matrix4x4::identity())
{
	// Derive initial yaw/pitch from default eye/target
	const math::Vector3 fwd = math::normalize(target_ - eye_);
	pitch_ = std::asin(math::clamp(fwd.y, -1.0f, 1.0f));
	yaw_   = std::atan2(fwd.x, fwd.z);
	rebuild();
}


void Camera::setLookAt(const math::Vector3& eye, const math::Vector3& target, const math::Vector3& up)
{
	const math::Vector3 direction = target - eye;
	const float direction_length_sq = direction.lengthSq();
	if (!std::isfinite(direction_length_sq) || direction_length_sq <= 0.0f)
	{
		LOG_WARNING("Camera", "Ignored invalid look-at direction. Eye and target must be finite and distinct.");
		return;
	}

	const math::Vector3 fwd = math::normalize(direction);
	const float right_length_sq = math::cross(up, fwd).lengthSq();
	constexpr float kMinSinSquared = math::constants::kEpsilon * math::constants::kEpsilon;
	if (!std::isfinite(right_length_sq) || right_length_sq <= kMinSinSquared * up.lengthSq())
	{
		LOG_WARNING("Camera", "Ignored invalid look-at up vector. It must be finite, nonzero and independent of the view direction.");
		return;
	}

	// Arguments can reference this camera's current pose.
	const math::Vector3 next_target = target;
	const math::Vector3 next_up = up;
	eye_    = eye;
	target_ = next_target;
	up_     = next_up;

	// Derive yaw/pitch from the new forward vector
	pitch_ = std::asin(math::clamp(fwd.y, -1.0f, 1.0f));
	yaw_   = std::atan2(fwd.x, fwd.z);

	rebuild();
}


void Camera::setPerspective(float fovYRadians, float aspect, float zNear, float zFar)
{
	fovYRadians_ = fovYRadians;
	aspect_ = aspect;
	zNear_ = zNear;
	zFar_ = zFar;
	rebuild();
}


void Camera::setPosition(const math::Vector3& eye)
{
	eye_ = eye;
	rebuild();
}


void Camera::setTarget(const math::Vector3& target)
{
	target_ = target;
	rebuild();
}


void Camera::setUp(const math::Vector3& up)
{
	up_ = up;
	rebuild();
}


void Camera::setAspect(float aspect)
{
	aspect_ = aspect;
	rebuild();
}


void Camera::setFovY(float fovYRadians)
{
	fovYRadians_ = fovYRadians;
	rebuild();
}


void Camera::setNearFar(float zNear, float zFar)
{
	zNear_ = zNear;
	zFar_ = zFar;
	rebuild();
}


void Camera::setProjectionJitter(const math::Vector2& jitter_ndc)
{
	projection_jitter_ndc_ = jitter_ndc;
	rebuild();
}


void Camera::rotate(float yawDegrees, float pitchDegrees)
{
	constexpr float kMaxPitch = math::constants::kHalfPi - 0.001f;

	yaw_   += math::radians(yawDegrees);
	pitch_ -= math::radians(pitchDegrees);
	pitch_  = math::clamp(pitch_, -kMaxPitch, kMaxPitch);

	rebuildFromAngles();
}


void Camera::move(float forward, float right, float up)
{
	// Forward along the actual view direction (free camera, not grounded)
	const math::Vector3 fwd_dir = math::normalize(math::Vector3(std::cos(pitch_) * std::sin(yaw_), std::sin(pitch_), std::cos(pitch_) * std::cos(yaw_)));
	const math::Vector3 right_dir = math::normalize(math::Vector3(std::cos(yaw_), 0.0f, -std::sin(yaw_)));
	const math::Vector3 world_up(0.0f, 1.0f, 0.0f);

	const math::Vector3 delta = fwd_dir * forward + right_dir * right + world_up * up;
	eye_    = eye_    + delta;
	target_ = target_ + delta;
	rebuild();
}


// Invert the rigid view transform and the camera's D3D perspective projection.
math::Matrix4x4 Camera::buildInverseViewProjection(const math::Vector3& view_origin) const
{
	const math::Matrix4x4& view = getViewMatrix();
	const math::Matrix4x4& projection = getProjectionMatrix();
	const math::Matrix4x4 inverse_view = {
		view.m00, view.m10, view.m20, view_origin.x,
		view.m01, view.m11, view.m21, view_origin.y,
		view.m02, view.m12, view.m22, view_origin.z,
		0.0f, 0.0f, 0.0f, 1.0f
	};
	const math::Matrix4x4 inverse_projection = {
		1.0f / projection.m00, 0.0f, 0.0f, -projection.m02 / projection.m00,
		0.0f, 1.0f / projection.m11, 0.0f, -projection.m12 / projection.m11,
		0.0f, 0.0f, 0.0f, 1.0f,
		0.0f, 0.0f, 1.0f / projection.m23, -projection.m22 / projection.m23
	};
	return inverse_view * inverse_projection;
}


void Camera::rebuild()
{
	view_ = math::lookAtLH(eye_, target_, up_);
	projection_ = math::perspectiveFovLH(fovYRadians_, aspect_, zNear_, zFar_);
	projection_.m02 = projection_jitter_ndc_.x;
	projection_.m12 = projection_jitter_ndc_.y;
	viewProjection_ = projection_ * view_;
	frustum_ = math::Frustum::fromViewProjection(viewProjection_);
}


void Camera::rebuildFromAngles()
{
	// Reconstruct forward from yaw/pitch (LH: +Z is forward, +Y is up)
	const float fwd_x = std::cos(pitch_) * std::sin(yaw_);
	const float fwd_y = std::sin(pitch_);
	const float fwd_z = std::cos(pitch_) * std::cos(yaw_);

	const float dist = (target_ - eye_).length();
	target_ = eye_ + math::Vector3(fwd_x, fwd_y, fwd_z) * dist;
	rebuild();
}

}  // namespace scene
