#pragma once

#include <engine/math/matrix.h>

#include <cstdint>


namespace render {

struct AmbientOcclusionConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 view_projection;
	float radius;
	float visibility_power;
};

static_assert(sizeof(AmbientOcclusionConstants) == 34 * sizeof(uint32_t));

}  // namespace render
