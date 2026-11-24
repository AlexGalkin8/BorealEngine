#include "environmentlightingcache.hpp"

#include "environmentlighting.hpp"
#include "interface/gpuresourcemanager.h"

#include <engine/core/asset/hdrimageloader.h>
#include <engine/core/utility/log.h>


namespace render {

EnvironmentLightingCache::EnvironmentLightingCache(GpuResourceManager& resource_manager)
	: resource_manager_(resource_manager)
{}


EnvironmentTextures EnvironmentLightingCache::getOrCreate(const std::string& path)
{
	if (path.empty())
	{
		return {};
	}

	const auto [entry, inserted] = environment_textures_.try_emplace(path);
	if (!inserted)
	{
		return entry->second;
	}

	const asset::LoadedHdrImage image = asset::loadHdrImage(path);
	if (image.pixels.empty())
	{
		LOG_WARNING("Sky", "Failed to load HDR environment '{}'.", path);
		return {};
	}

	const auto upload = [&](const ITexture::Desc& desc, const std::vector<float>& pixels, const char* name) -> ITexture*
	{
		ITexture* texture = resource_manager_.createTexture(desc);
		if (!texture)
		{
			LOG_WARNING("Sky", "Failed to allocate {} for HDR environment '{}'.", name, path);
			return nullptr;
		}

		SET_RENDER_OBJECT_DEBUG_NAME(*texture, name);
		texture->uploadPixels(pixels.data(), static_cast<uint32_t>(pixels.size() * sizeof(float)));
		return texture;
	};

	const auto upload_image = [&](const asset::LoadedHdrImage& source, const char* name)
	{
		ITexture::Desc desc = {};
		desc.width = source.width;
		desc.height = source.height;
		desc.format = ETextureFormat::kRGBA32_Float;
		return upload(desc, source.pixels, name);
	};

	EnvironmentTextures& environment = entry->second;
	environment.radiance = upload_image(image, "SkyEnvironment");
	environment.diffuse_irradiance = upload_image(buildDiffuseIrradiance(image), "DiffuseIrradiance");

	if (!specular_brdf_lut_)
	{
		specular_brdf_lut_ = upload_image(buildSpecularBrdfLut(), "SpecularBRDFLut");
	}
	if (specular_brdf_lut_)
	{
		const PrefilteredEnvironment specular = buildSpecularEnvironment(image);
		ITexture::Desc cube_desc = {};
		cube_desc.width = specular.face_size;
		cube_desc.height = specular.face_size;
		cube_desc.mipCount = specular.mip_count;
		cube_desc.format = ETextureFormat::kRGBA32_Float;
		cube_desc.cube = true;
		environment.specular_radiance = upload(cube_desc, specular.pixels, "PrefilteredSpecularEnvironment");
	}
	return environment;
}

}  // namespace render
