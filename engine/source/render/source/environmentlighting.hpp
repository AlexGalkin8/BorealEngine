#pragma once

#include <cstdint>
#include <vector>


namespace asset {
struct LoadedHdrImage;
}  // namespace asset


namespace render {

// Store irradiance divided by pi so a Lambertian lookup needs only the material weight.
asset::LoadedHdrImage buildDiffuseIrradiance(const asset::LoadedHdrImage& environment);

struct PrefilteredEnvironment
{
	uint32_t face_size = 0;
	uint32_t mip_count = 0;
	std::vector<float> pixels;
};

PrefilteredEnvironment buildSpecularEnvironment(const asset::LoadedHdrImage& environment);
asset::LoadedHdrImage buildSpecularBrdfLut();

}  // namespace render
