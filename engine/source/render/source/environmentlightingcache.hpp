#pragma once

#include <string>
#include <unordered_map>


namespace render {

class GpuResourceManager;
class ITexture;


struct EnvironmentTextures
{
	ITexture* radiance = nullptr;
	ITexture* diffuse_irradiance = nullptr;
	ITexture* specular_radiance = nullptr;
};


class EnvironmentLightingCache
{
public:
	explicit EnvironmentLightingCache(GpuResourceManager& resource_manager);

	EnvironmentTextures getOrCreate(const std::string& path);

	const ITexture* getSpecularBrdfLut() const { return specular_brdf_lut_; }

private:
	GpuResourceManager& resource_manager_;
	std::unordered_map<std::string, EnvironmentTextures> environment_textures_;
	ITexture* specular_brdf_lut_ = nullptr;
};

}  // namespace render
