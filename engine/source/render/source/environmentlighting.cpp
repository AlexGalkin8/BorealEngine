#include "environmentlighting.hpp"

#include <engine/core/asset/hdrimageloader.h>
#include <engine/core/utility/assert.h>
#include <engine/math/math_utils.h>

#include <algorithm>
#include <array>
#include <cmath>


namespace render {

static math::Vector3 sampleEnvironment(const asset::LoadedHdrImage& image, const math::Vector3& direction)
{
	const float u = std::atan2(direction.x, direction.z) / math::constants::kTwoPi + 0.5f;
	const float v = std::acos(std::clamp(direction.y, -1.0f, 1.0f)) / math::constants::kPi;
	const float x = u * image.width - 0.5f;
	const float y = v * image.height - 0.5f;
	const int32_t floor_x = static_cast<int32_t>(std::floor(x));
	const int32_t floor_y = static_cast<int32_t>(std::floor(y));
	const int32_t width = static_cast<int32_t>(image.width);
	const int32_t last_row = static_cast<int32_t>(image.height) - 1;
	const int32_t x0 = (floor_x + width) % width;
	const int32_t x1 = (x0 + 1) % width;
	const int32_t y0 = std::clamp(floor_y, 0, last_row);
	const int32_t y1 = std::clamp(floor_y + 1, 0, last_row);
	const float fx = x - floor_x;
	const float fy = y - floor_y;

	const auto texel = [&](int32_t column, int32_t row)
	{
		const size_t offset = (static_cast<size_t>(row) * image.width + column) * 4;
		return math::Vector3(image.pixels[offset], image.pixels[offset + 1], image.pixels[offset + 2]);
	};
	const math::Vector3 top = math::Vector3::lerp(texel(x0, y0), texel(x1, y0), fx);
	const math::Vector3 bottom = math::Vector3::lerp(texel(x0, y1), texel(x1, y1), fx);
	return math::Vector3::lerp(top, bottom, fy);
}


asset::LoadedHdrImage buildDiffuseIrradiance(const asset::LoadedHdrImage& environment)
{
	ASSERT_MSG_RETURN_EMPTY(environment.width > 0 && environment.height > 0 &&
		environment.pixels.size() == static_cast<uint64_t>(environment.width) * environment.height * 4,
		"Diffuse irradiance requires a tightly packed HDR RGBA image");

	constexpr uint32_t kWidth = 64;
	constexpr uint32_t kHeight = 32;
	constexpr uint32_t kRadialSamples = 16;
	constexpr uint32_t kAzimuthSamples = 32;
	std::array<math::Vector3, kRadialSamples * kAzimuthSamples> samples;
	for (uint32_t ring = 0; ring < kRadialSamples; ++ring)
	{
		const float radius_squared = (ring + 0.5f) / kRadialSamples;
		const float radius = std::sqrt(radius_squared);
		const float z = std::sqrt(1.0f - radius_squared);
		for (uint32_t sector = 0; sector < kAzimuthSamples; ++sector)
		{
			const float phi = math::constants::kTwoPi * (sector + (ring % 2 == 0 ? 0.25f : 0.75f)) / kAzimuthSamples;
			samples[ring * kAzimuthSamples + sector] = { radius * std::cos(phi), radius * std::sin(phi), z };
		}
	}

	asset::LoadedHdrImage result = { kWidth, kHeight, std::vector<float>(kWidth * kHeight * 4) };
	for (uint32_t row = 0; row < kHeight; ++row)
	{
		const float theta = math::constants::kPi * (row + 0.5f) / kHeight;
		for (uint32_t column = 0; column < kWidth; ++column)
		{
			const float phi = math::constants::kTwoPi * ((column + 0.5f) / kWidth - 0.5f);
			const math::Vector3 normal(std::sin(theta) * std::sin(phi), std::cos(theta), std::sin(theta) * std::cos(phi));
			const math::Vector3 axis = std::abs(normal.y) < 0.99f
				? math::Vector3(0.0f, 1.0f, 0.0f) : math::Vector3(1.0f, 0.0f, 0.0f);
			const math::Vector3 tangent = math::cross(axis, normal).normalize();
			const math::Vector3 bitangent = math::cross(normal, tangent);
			math::Vector3 sum(0.0f, 0.0f, 0.0f);
			for (const math::Vector3& sample : samples)
			{
				const math::Vector3 direction = tangent * sample.x + bitangent * sample.y + normal * sample.z;
				sum += sampleEnvironment(environment, direction);
			}

			// The cosine-weighted PDF cancels the cosine and Lambertian 1/pi.
			const math::Vector3 value = sum / static_cast<float>(samples.size());
			const size_t offset = (static_cast<size_t>(row) * kWidth + column) * 4;
			result.pixels[offset] = value.x;
			result.pixels[offset + 1] = value.y;
			result.pixels[offset + 2] = value.z;
			result.pixels[offset + 3] = 1.0f;
		}
	}
	return result;
}

}  // namespace render
