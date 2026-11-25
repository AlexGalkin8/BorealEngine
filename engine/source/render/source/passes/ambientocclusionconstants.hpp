#pragma once

#include <engine/math/matrix.h>

#include <cstdint>


namespace render {

struct AmbientOcclusionConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 view_projection;
};

static_assert(sizeof(AmbientOcclusionConstants) == 32 * sizeof(uint32_t));

}  // namespace render
