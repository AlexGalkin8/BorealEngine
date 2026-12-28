#include "textureassetformat.hpp"

#include <engine/asset/assetregistry.h>


namespace asset {

std::optional<TexturePixels> readTextureMip(const std::filesystem::path& path, AssetId expected, uint32_t level)
{
	file::Reader reader;
	const auto info = openTexture(reader, path);
	if (!info || info->id != expected || level >= info->mip_count)
	{
		return {};
	}
	TexturePixels pixels(reader.chunks()[level + 1].size);
	if (!reader.read(level + 1, std::as_writable_bytes(std::span(pixels))))
	{
		return {};
	}
	return pixels;
}


std::optional<LoadedTextureData> readTextureAsset(const std::filesystem::path& path, AssetId expected)
{
	file::Reader reader;
	const auto info = openTexture(reader, path);
	if (!info || info->id != expected)
	{
		return {};
	}
	LoadedTextureData texture;
	texture.width = info->width;
	texture.height = info->height;
	texture.component_count = info->channels;
	texture.name = assetPathText(path.stem());
	texture.uri = assetPathText(path);
	auto& mips = info->srgb ? texture.srgb_mips : texture.linear_mips;
	mips.compression = info->compression;
	const auto chunks = reader.chunks().first(info->mip_count + 1);
	size_t total = 0;
	for (const auto& chunk : chunks.subspan(1))
	{
		total += chunk.size;
	}
	mips.pixels.resize(total);
	auto bytes = std::as_writable_bytes(std::span(mips.pixels));
	for (size_t i = 1; i < chunks.size(); ++i)
	{
		if (!reader.read(i, bytes.first(chunks[i].size)))
		{
			return {};
		}
		bytes = bytes.subspan(chunks[i].size);
	}
	return texture;
}

}  // namespace asset
