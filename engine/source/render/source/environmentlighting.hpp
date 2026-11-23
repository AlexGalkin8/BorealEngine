#pragma once


namespace asset {
struct LoadedHdrImage;
}  // namespace asset


namespace render {

// Store irradiance divided by pi so a Lambertian lookup needs only the material weight.
asset::LoadedHdrImage buildDiffuseIrradiance(const asset::LoadedHdrImage& environment);

}  // namespace render
