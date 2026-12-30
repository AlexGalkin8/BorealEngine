#include "environmentlightingcache.hpp"

#include "environmentlighting.hpp"

#include <engine/asset/sceneasset.h>
#include <engine/core/utility/log.h>

#include <algorithm>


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

	Entry& environment = environment_textures_[path];
	if (environment.complete() || environment.source_unavailable || std::chrono::steady_clock::now() < environment.retry_at)
	{
		return environment.view();
	}

	const asset::LoadedHdrImage image = asset::loadEnvironmentImage(path);
	if (image.pixels.empty())
	{
		LOG_WARNING("Sky", "Failed to load HDR environment '{}'.", path);
		environment.source_unavailable = true;
		return environment.view();
	}

	const auto upload = [&](const ITexture::Desc& desc, const std::vector<float>& pixels, const char* name) -> UniqueTexture
	{
		auto texture = resource_manager_.createUniqueTexture(desc, EGpuMemoryGroup::kEnvironment);
		if (!texture)
		{
			LOG_WARNING("Sky", "Failed to allocate {} for HDR environment '{}'.", name, path);
			return nullptr;
		}

		SET_RENDER_OBJECT_DEBUG_NAME(*texture, name);
		if (!texture->uploadPixels(pixels.data(), static_cast<uint32_t>(pixels.size() * sizeof(float))))
		{
			LOG_WARNING("Sky", "Failed to upload {} for HDR environment '{}'.", name, path);
			return nullptr;
		}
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

	// Published textures can still be referenced by earlier frames. Only fill missing slots.
	if (!environment.radiance)
	{
		environment.radiance = upload_image(image, "SkyEnvironment");
	}
	if (!environment.diffuse_irradiance)
	{
		environment.diffuse_irradiance = upload_image(buildDiffuseIrradiance(image), "DiffuseIrradiance");
	}

	if (!specular_brdf_lut_)
	{
		specular_brdf_lut_ = upload_image(buildSpecularBrdfLut(), "SpecularBRDFLut");
	}
	if (specular_brdf_lut_ && !environment.specular_radiance)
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
	if (!environment.complete())
	{
		// Avoid decoding and filtering an HDR image every frame during sustained GPU memory pressure.
		environment.retry_at = std::chrono::steady_clock::now() + environment.retry_delay;
		environment.retry_delay = std::min(environment.retry_delay * 2, std::chrono::seconds{ 30 });
	}
	return environment.view();
}

}  // namespace render
