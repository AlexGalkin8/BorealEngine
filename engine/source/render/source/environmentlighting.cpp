#include "environmentlighting.hpp"

#include <engine/core/asset/hdrimageloader.h>
#include <engine/core/utility/assert.h>
#include <engine/math/math_utils.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>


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
	// Subdivide wide source texels so even a tiny HDR image covers the full hemisphere during integration.
	const uint32_t columns_per_texel = (kWidth - 1) / environment.width + 1;
	const uint32_t rows_per_texel = (kHeight - 1) / environment.height + 1;
	const uint32_t integration_width = environment.width * columns_per_texel;
	const uint32_t integration_height = environment.height * rows_per_texel;
	const uint32_t sample_width = std::min(integration_width, 128u);
	const uint32_t sample_height = std::min(integration_height, 64u);

	struct IrradianceSample
	{
		math::Vector3 direction;
		math::Vector3 weighted_radiance;
	};
	// A reduced cell follows the source texel boundaries, including when the resolutions do not divide evenly.
	const auto source_cell_center = [](uint32_t cell, uint32_t source_extent, uint32_t sample_extent)
	{
		const uint64_t first = (static_cast<uint64_t>(cell) * source_extent + sample_extent - 1) / sample_extent;
		const uint64_t end = (static_cast<uint64_t>(cell + 1) * source_extent + sample_extent - 1) / sample_extent;
		return (static_cast<float>(first) + static_cast<float>(end)) * (0.5f / source_extent);
	};

	std::vector<IrradianceSample> samples(sample_width * sample_height);
	for (uint32_t row = 0; row < sample_height; ++row)
	{
		const float theta = math::constants::kPi * source_cell_center(row, integration_height, sample_height);
		for (uint32_t column = 0; column < sample_width; ++column)
		{
			const float u = source_cell_center(column, integration_width, sample_width);
			const float phi = math::constants::kTwoPi * (u - 0.5f);
			samples[row * sample_width + column].direction =
				{ std::sin(theta) * std::sin(phi), std::cos(theta), std::sin(theta) * std::cos(phi) };
		}
	}

	// Integrate the energy of every source texel before evaluating the cosine kernel on the reduced grid.
	for (uint32_t row = 0; row < integration_height; ++row)
	{
		const double theta_start = static_cast<double>(math::constants::kPi) * row / integration_height;
		const double theta_end = static_cast<double>(math::constants::kPi) * (row + 1) / integration_height;
		const float solid_angle = static_cast<float>((std::cos(theta_start) - std::cos(theta_end)) * math::constants::kTwoPi / integration_width);
		const size_t sample_row = (static_cast<uint64_t>(row) * sample_height / integration_height) * sample_width;
		for (uint32_t column = 0; column < integration_width; ++column)
		{
			const size_t sample_column = static_cast<uint64_t>(column) * sample_width / integration_width;
			const size_t offset = (static_cast<size_t>(row / rows_per_texel) * environment.width + column / columns_per_texel) * 4;
			const math::Vector3 radiance(environment.pixels[offset], environment.pixels[offset + 1], environment.pixels[offset + 2]);
			samples[sample_row + sample_column].weighted_radiance += radiance * solid_angle;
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
			math::Vector3 sum(0.0f, 0.0f, 0.0f);
			for (const IrradianceSample& sample : samples)
			{
				sum += sample.weighted_radiance * std::max(math::dot(normal, sample.direction), 0.0f);
			}

			const math::Vector3 value = sum / math::constants::kPi;
			const size_t offset = (static_cast<size_t>(row) * kWidth + column) * 4;
			result.pixels[offset] = value.x;
			result.pixels[offset + 1] = value.y;
			result.pixels[offset + 2] = value.z;
			result.pixels[offset + 3] = 1.0f;
		}
	}
	return result;
}

static constexpr uint32_t kSpecularSamples = 128;
static constexpr float kMinPbrRoughness = 0.05f; // Match the lower bound in brdf.hlsli.


static float radicalInverse(uint32_t bits)
{
	bits = (bits << 16) | (bits >> 16);
	bits = ((bits & 0x55555555u) << 1) | ((bits & 0xaaaaaaaau) >> 1);
	bits = ((bits & 0x33333333u) << 2) | ((bits & 0xccccccccu) >> 2);
	bits = ((bits & 0x0f0f0f0fu) << 4) | ((bits & 0xf0f0f0f0u) >> 4);
	bits = ((bits & 0x00ff00ffu) << 8) | ((bits & 0xff00ff00u) >> 8);
	return static_cast<float>(bits) * (1.0f / 4294967296.0f);
}


static std::array<math::Vector3, kSpecularSamples> buildGgxHalfVectors(float roughness)
{
	const float clamped_roughness = std::max(roughness, kMinPbrRoughness);
	const float alpha = clamped_roughness * clamped_roughness;
	const float alpha_squared = alpha * alpha;
	std::array<math::Vector3, kSpecularSamples> half_vectors;
	for (uint32_t index = 0; index < kSpecularSamples; ++index)
	{
		const float phi = math::constants::kTwoPi * index / kSpecularSamples;
		const float u = radicalInverse(index);
		const float z = std::sqrt((1.0f - u) / ((1.0f - u) + alpha_squared * u));
		const float radial = std::sqrt(std::max(1.0f - z * z, 0.0f));
		half_vectors[index] = { radial * std::cos(phi), radial * std::sin(phi), z };
	}
	return half_vectors;
}


PrefilteredEnvironment buildSpecularEnvironment(const asset::LoadedHdrImage& environment)
{
	ASSERT_MSG_RETURN_EMPTY(environment.width > 0 && environment.height > 0 &&
		environment.pixels.size() == static_cast<uint64_t>(environment.width) * environment.height * 4,
		"Specular filtering requires a tightly packed HDR RGBA image");

	constexpr uint32_t kFaceSize = 64;
	constexpr uint32_t kMipCount = 7;
	constexpr math::Vector3 kFaceNormal[] = {
		{ 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f },
		{ 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, -1.0f }
	};
	constexpr math::Vector3 kFaceRight[] = {
		{ 0.0f, 0.0f, -1.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f },
		{ 1.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f }
	};
	constexpr math::Vector3 kFaceDown[] = {
		{ 0.0f, -1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
		{ 0.0f, 0.0f, -1.0f }, { 0.0f, -1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }
	};

	std::array<std::array<math::Vector3, kSpecularSamples>, kMipCount> light_vectors;
	uint32_t texels_per_face = 0;
	for (uint32_t mip = 0; mip < kMipCount; ++mip)
	{
		const uint32_t extent = kFaceSize >> mip;
		texels_per_face += extent * extent;
		const float roughness = static_cast<float>(mip) / (kMipCount - 1);
		const std::array<math::Vector3, kSpecularSamples> half_vectors = buildGgxHalfVectors(roughness);
		for (uint32_t index = 0; index < kSpecularSamples; ++index)
		{
			const math::Vector3& half_vector = half_vectors[index];
			light_vectors[mip][index] = half_vector * (2.0f * half_vector.z) - math::Vector3(0.0f, 0.0f, 1.0f);
		}
	}

	PrefilteredEnvironment result = { kFaceSize, kMipCount, {} };
	result.pixels.reserve(std::size(kFaceNormal) * texels_per_face * 4);
	for (size_t face = 0; face < std::size(kFaceNormal); ++face)
	{
		for (uint32_t mip = 0; mip < kMipCount; ++mip)
		{
			const uint32_t extent = kFaceSize >> mip;
			for (uint32_t row = 0; row < extent; ++row)
			{
				const float t = 2.0f * (row + 0.5f) / extent - 1.0f;
				for (uint32_t column = 0; column < extent; ++column)
				{
					const float s = 2.0f * (column + 0.5f) / extent - 1.0f;
					const math::Vector3 normal = (kFaceNormal[face] + kFaceRight[face] * s + kFaceDown[face] * t).normalize();
					math::Vector3 value;
					if (mip == 0)
					{
						value = sampleEnvironment(environment, normal);
					}
					else
					{
						// Split-sum filtering assumes N = V = R for the environment lookup.
						const math::Vector3 axis = std::abs(normal.y) < 0.99f
							? math::Vector3(0.0f, 1.0f, 0.0f) : math::Vector3(1.0f, 0.0f, 0.0f);
						const math::Vector3 tangent = math::cross(axis, normal).normalize();
						const math::Vector3 bitangent = math::cross(normal, tangent);
						math::Vector3 weighted_sum(0.0f, 0.0f, 0.0f);
						float weight = 0.0f;
						for (const math::Vector3& light : light_vectors[mip])
						{
							if (light.z <= 0.0f)
							{
								continue;
							}
							const math::Vector3 direction = tangent * light.x + bitangent * light.y + normal * light.z;
							weighted_sum += sampleEnvironment(environment, direction) * light.z;
							weight += light.z;
						}
						value = weighted_sum / weight;
					}

					result.pixels.insert(result.pixels.end(), { value.x, value.y, value.z, 1.0f });
				}
			}
		}
	}
	return result;
}


static float maskingSmithGgx(float cosine, float alpha_squared)
{
	const float cosine_squared = cosine * cosine;
	return 2.0f * cosine / (cosine + std::sqrt(cosine_squared + alpha_squared * (1.0f - cosine_squared)));
}


asset::LoadedHdrImage buildSpecularBrdfLut()
{
	constexpr uint32_t kExtent = 128;
	asset::LoadedHdrImage result = { kExtent, kExtent, std::vector<float>(kExtent * kExtent * 4) };
	for (uint32_t row = 0; row < kExtent; ++row)
	{
		const float roughness = (row + 0.5f) / kExtent;
		const float clamped_roughness = std::max(roughness, kMinPbrRoughness);
		const float alpha = clamped_roughness * clamped_roughness;
		const float alpha_squared = alpha * alpha;
		const std::array<math::Vector3, kSpecularSamples> half_vectors = buildGgxHalfVectors(roughness);
		float average_albedo = 0.0f;
		for (uint32_t column = 0; column < kExtent; ++column)
		{
			const float n_dot_v = (column + 0.5f) / kExtent;
			const math::Vector3 view(std::sqrt(1.0f - n_dot_v * n_dot_v), 0.0f, n_dot_v);
			const float view_mask = maskingSmithGgx(n_dot_v, alpha_squared);
			float scale = 0.0f;
			float bias = 0.0f;
			for (const math::Vector3& half_vector : half_vectors)
			{
				const float v_dot_h = std::clamp(math::dot(view, half_vector), 0.0f, 1.0f);
				const float n_dot_l = std::clamp(2.0f * v_dot_h * half_vector.z - n_dot_v, 0.0f, 1.0f);
				if (n_dot_l <= 0.0f)
				{
					continue;
				}

				const float visibility = view_mask * maskingSmithGgx(n_dot_l, alpha_squared) * v_dot_h /
					(half_vector.z * n_dot_v);
				const float grazing = 1.0f - v_dot_h;
				const float grazing_squared = grazing * grazing;
				const float fresnel = grazing_squared * grazing_squared * grazing;
				scale += (1.0f - fresnel) * visibility;
				bias += fresnel * visibility;
			}
			const size_t offset = (static_cast<size_t>(row) * kExtent + column) * 4;
			result.pixels[offset] = scale / kSpecularSamples;
			result.pixels[offset + 1] = bias / kSpecularSamples;
			result.pixels[offset + 3] = 1.0f;
			// With unit Fresnel, scale + bias is the directional albedo E(mu) of single-scatter GGX.
			const float albedo = std::min(result.pixels[offset] + result.pixels[offset + 1], 1.0f);
			average_albedo += 2.0f * n_dot_v * albedo / kExtent;
		}

		// Store the compensation for the default dielectric in the unused blue channel.
		// This is the cosine-weighted mean of exact unpolarized Fresnel at IOR 1.5 (F0 = 0.04).
		constexpr float kAverageFresnel = 0.09177796f;
		const float multiscatter = kAverageFresnel * average_albedo / (1.0f - kAverageFresnel * (1.0f - average_albedo));
		for (uint32_t column = 0; column < kExtent; ++column)
		{
			const size_t offset = (static_cast<size_t>(row) * kExtent + column) * 4;
			const float albedo = std::clamp(result.pixels[offset] + result.pixels[offset + 1], 1e-6f, 1.0f);
			result.pixels[offset + 2] = 1.0f + multiscatter * ((1.0f - albedo) / albedo);
		}
	}
	return result;
}

}  // namespace render
