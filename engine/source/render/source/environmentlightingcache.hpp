#pragma once

#include "interface/gpuresourcemanager.h"

#include <string>
#include <unordered_map>


namespace render {

// Borrowed until the owning environment cache is destroyed.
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

	const ITexture* getSpecularBrdfLut() const { return specular_brdf_lut_.get(); }

private:
	struct Entry
	{
		UniqueTexture radiance;
		UniqueTexture diffuse_irradiance;
		UniqueTexture specular_radiance;

		EnvironmentTextures view() const
		{
			return { radiance.get(), diffuse_irradiance.get(), specular_radiance.get() };
		}
	};

	GpuResourceManager& resource_manager_;
	std::unordered_map<std::string, Entry> environment_textures_;
	UniqueTexture specular_brdf_lut_;
};

}  // namespace render
