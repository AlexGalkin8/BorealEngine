#pragma once

#include <engine/math/matrix.h>

#include <cstdint>


namespace render {

enum class EScreenSpaceNoisePattern : uint32_t;

struct AmbientOcclusionConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 view_projection;
	float radius;
	float visibility_power;
	EScreenSpaceNoisePattern noise_pattern;
	uint32_t sample_count;
};

static_assert(sizeof(AmbientOcclusionConstants) == 36 * sizeof(uint32_t));

}  // namespace render
