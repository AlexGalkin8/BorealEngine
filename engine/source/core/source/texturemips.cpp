#include <engine/core/asset/texturemips.h>

#include <engine/core/asset/modelloader.h>

#include <algorithm>
#include <array>
#include <cmath>


namespace asset {

std::vector<MaterialTextureUsage> getMaterialTextureUsage(std::span<const LoadedMaterialData> materials, size_t texture_count)
{
	std::vector<MaterialTextureUsage> usage(texture_count);
	const auto mark_usage = [&usage](int32_t index, bool MaterialTextureUsage::*member)
	{
		if (index >= 0 && static_cast<size_t>(index) < usage.size())
		{
			usage[index].*member = true;
		}
	};
	for (const LoadedMaterialData& material : materials)
	{
		const int32_t base_color = material.base_color_texture_index;
		mark_usage(base_color, &MaterialTextureUsage::srgb);
		if (material.alpha_mode == EAlphaMode::kMask || material.alpha_cutoff >= 0.0f)
		{
			mark_usage(base_color, &MaterialTextureUsage::preserve_alpha_mask);
		}
		if (material.alpha_mode == EAlphaMode::kBlend)
		{
			mark_usage(base_color, &MaterialTextureUsage::color_alpha);
		}
		mark_usage(material.emissive_texture_index, &MaterialTextureUsage::srgb);
		mark_usage(material.specular_glossiness_texture_index, &MaterialTextureUsage::srgb);
		mark_usage(material.specular_glossiness_texture_index, &MaterialTextureUsage::color_alpha);
		mark_usage(material.normal_texture_index, &MaterialTextureUsage::normal);
		mark_usage(material.metallic_roughness_texture_index, &MaterialTextureUsage::metallic_roughness);
		mark_usage(material.occlusion_texture_index, &MaterialTextureUsage::occlusion);
	}
	return usage;
}


TexturePixels packTexturePixels(const LoadedTextureData& texture)
{
	if (texture.width <= 0 || texture.height <= 0 || (texture.component_count != 3 && texture.component_count != 4))
	{
		return {};
	}

	const size_t count = static_cast<size_t>(texture.width) * static_cast<size_t>(texture.height);
	const size_t source_size = count * static_cast<size_t>(texture.component_count);
	if (texture.pixel_data.size() < source_size)
	{
		return {};
	}
	const uint8_t* source = texture.pixel_data.data();
	if (texture.component_count == 4)
	{
		return TexturePixels(source, source + source_size);
	}

	TexturePixels pixels(count * 4);
	for (size_t i = 0; i < count; ++i)
	{
		pixels[i * 4] = source[i * 3];
		pixels[i * 4 + 1] = source[i * 3 + 1];
		pixels[i * 4 + 2] = source[i * 3 + 2];
		pixels[i * 4 + 3] = 255;
	}
	return pixels;
}



struct SrgbMipLookup
{
	std::array<uint32_t, 256> linear{};
	std::array<uint8_t, 65536> encoded{};

	SrgbMipLookup()
	{
		for (uint32_t index = 0; index < linear.size(); ++index)
		{
			const double srgb = index / 255.0;
			const double value = srgb <= 0.04045 ? srgb / 12.92 : std::pow((srgb + 0.055) / 1.055, 2.4);
			linear[index] = static_cast<uint32_t>(std::lround(value * 65535.0));
		}
		for (uint32_t index = 0; index < encoded.size(); ++index)
		{
			const double value = index / 65535.0;
			const double srgb = value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
			encoded[index] = static_cast<uint8_t>(std::lround(srgb * 255.0));
		}
	}
};


void appendTextureMips(TexturePixels& pixels, uint32_t width, uint32_t height, bool srgb)
{
	static const SrgbMipLookup lookup;
	size_t source_offset = 0;
	while (width > 1 || height > 1)
	{
		const uint32_t next_width = std::max(1u, width / 2);
		const uint32_t next_height = std::max(1u, height / 2);
		const size_t output_offset = pixels.size();
		pixels.resize(output_offset + static_cast<size_t>(next_width) * next_height * 4);
		for (uint32_t y = 0; y < next_height; ++y)
		{
			const uint32_t begin_y = y * height / next_height;
			const uint32_t end_y = (y + 1) * height / next_height;
			for (uint32_t x = 0; x < next_width; ++x)
			{
				const uint32_t begin_x = x * width / next_width;
				const uint32_t end_x = (x + 1) * width / next_width;
				const uint32_t count = (end_y - begin_y) * (end_x - begin_x);
				std::array<uint32_t, 4> sum{};
				for (uint32_t sample_y = begin_y; sample_y < end_y; ++sample_y)
				{
					for (uint32_t sample_x = begin_x; sample_x < end_x; ++sample_x)
					{
						const size_t source = source_offset + (static_cast<size_t>(sample_y) * width + sample_x) * 4;
						for (uint32_t channel = 0; channel < 4; ++channel)
						{
							const uint8_t sample = pixels[source + channel];
							sum[channel] += srgb && channel < 3 ? lookup.linear[sample] : sample;
						}
					}
				}

				const size_t destination = output_offset + (static_cast<size_t>(y) * next_width + x) * 4;
				for (uint32_t channel = 0; channel < 4; ++channel)
				{
					const uint32_t average = (sum[channel] + count / 2) / count;
					pixels[destination + channel] = srgb && channel < 3 ? lookup.encoded[average] : static_cast<uint8_t>(average);
				}
			}
		}
		source_offset = output_offset;
		width = next_width;
		height = next_height;
	}
}


}  // namespace asset
