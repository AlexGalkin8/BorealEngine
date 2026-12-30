#include <engine/scene/camera.h>
#include <engine/math/projection.h>

#include <cmath>
#include <cstdio>
#include <limits>


namespace {

bool finitePose(const scene::Camera& camera)
{
	for (float value : camera.getViewMatrix().flat) if (!std::isfinite(value)) return false;
	for (float value : camera.getViewProjectionMatrix().flat) if (!std::isfinite(value)) return false;
	for (const math::Plane& plane : camera.getFrustum().planes)
	{
		if (!std::isfinite(plane.d) || !std::isfinite(plane.normal.lengthSq())) return false;
	}
	return true;
}

}  // namespace


int main()
{
	using math::Vector3;
	const Vector3 eye(2, 1, -8), target(0, 3, 5), up(0.5f, 4, 1);
	scene::Camera camera;
	camera.setLookAt(eye, target, up);
	if (camera.getViewMatrix() != math::lookAtLH(eye, target, up) || !finitePose(camera)) return 1;

	scene::Camera reference = camera;
	const auto rejected = [&](Vector3 from, Vector3 to, Vector3 vertical)
	{
		camera.setLookAt(from, to, vertical);
		return camera.getPosition() == eye && camera.getTarget() == target && camera.getUp() == up &&
			camera.getViewProjectionMatrix() == reference.getViewProjectionMatrix() && finitePose(camera);
	};
	const float nan = std::numeric_limits<float>::quiet_NaN();
	if (!rejected(eye, eye, up)) return 2;
	if (!rejected({ nan, 1, 0 }, target, up)) return 3;
	if (!rejected(eye, { 1, nan, 2 }, up)) return 4;
	if (!rejected(eye, target, { 3, 2, nan })) return 5;
	if (!rejected(eye, target, {})) return 6;
	if (!rejected({}, { 0, 1, 0 }, { 0, -3, 0 })) return 7;
	if (!rejected(eye, target, (target - eye) * 3.0f)) return 8;

	camera.rotate(4, -5);
	reference.rotate(4, -5);
	if (camera.getViewMatrix() != reference.getViewMatrix() || !finitePose(camera)) return 9;
	camera.setLookAt(eye, target, up);
	camera.setLookAt(camera.getTarget(), camera.getPosition(), camera.getUp());
	if (camera.getViewMatrix() != math::lookAtLH(target, eye, up) || !finitePose(camera)) return 10;
	camera.setLookAt({}, { 0, 1, 0 }, { 0, 0, 1 });
	if (camera.getViewMatrix() != math::lookAtLH({}, { 0, 1, 0 }, { 0, 0, 1 }) || !finitePose(camera)) return 11;
	std::puts("Camera look-at check passed");
}
