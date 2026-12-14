#include <engine/core/asset/texturemips.h>

#include <engine/core/asset/modelloader.h>
#include <engine/core/utility/log.h>

#include "../../../third_party/tinygltf/source/stb_image.h"

#include <Windows.h>
#include "../../../third_party/directxtex/DirectXTex.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string_view>
#include <utility>


namespace asset {

namespace {

constexpr uint32_t kBlockWidth = 4;
constexpr uint32_t kRgbaBytes = 4;
constexpr int32_t kMaxTextureDimension = 16384;
// Bump the cache version when mip generation or compression changes.
constexpr std::string_view kTextureCacheVersion = "bc-directxtex-v1";


struct FreeString
{
	void operator()(wchar_t* value) const { std::free(value); }
};


std::unique_ptr<wchar_t, FreeString> readEnvironment(const wchar_t* name)
{
	wchar_t* value = nullptr;
	_wdupenv_s(&value, nullptr, name);
	return std::unique_ptr<wchar_t, FreeString>(value);
}


const std::filesystem::path& getTextureCacheDirectory()
{
	static const std::filesystem::path directory = []
	{
		const auto override_directory = readEnvironment(L"BOREAL_TEXTURE_CACHE_DIR");
		const auto local_data = readEnvironment(L"LOCALAPPDATA");
		std::filesystem::path path;
		if (override_directory && *override_directory.get())
		{
			path = override_directory.get();
		}
		else if (local_data && *local_data.get())
		{
			path = std::filesystem::path(local_data.get()) / "BorealEngine" / "cache" / "textures";
		}
		if (path.empty())
		{
			return path;
		}
		path /= kTextureCacheVersion;
		std::error_code error;
		std::filesystem::create_directories(path, error);
		return error ? std::filesystem::path{} : path;
	}();
	return directory;
}


uint64_t hashTextureBytes(std::span<const uint8_t> bytes)
{
	uint64_t hash = 0xcbf29ce484222325ULL;
	for (uint8_t byte : bytes)
	{
		hash = (hash ^ byte) * 0x100000001b3ULL;
	}
	return hash;
}


struct CompressionFormat
{
	DXGI_FORMAT format;
	std::string_view extension;
};


CompressionFormat getCompressionFormat(EMaterialTextureCompression compression, bool srgb)
{
	switch (compression)
	{
		case EMaterialTextureCompression::kBC1: return { srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM, ".bc1" };
		case EMaterialTextureCompression::kBC3: return { srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM, ".bc3" };
		case EMaterialTextureCompression::kBC4: return { DXGI_FORMAT_BC4_UNORM, ".bc4" };
		case EMaterialTextureCompression::kBC5: return { DXGI_FORMAT_BC5_UNORM, ".bc5" };
		case EMaterialTextureCompression::kBC7: return { srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM, ".bc7" };
		case EMaterialTextureCompression::kNone: return { DXGI_FORMAT_UNKNOWN, {} };
	}
	return { DXGI_FORMAT_UNKNOWN, {} };
}


size_t getCompressedSize(uint32_t width, uint32_t height, DXGI_FORMAT format)
{
	const size_t block_bytes = DirectX::BitsPerPixel(format) * kBlockWidth * kBlockWidth / 8;
	size_t bytes = 0;
	for (;;)
	{
		bytes += static_cast<size_t>((width + 3) / 4) * ((height + 3) / 4) * block_bytes;
		if (width == 1 && height == 1)
		{
			return bytes;
		}
		width = std::max(1u, width / 2);
		height = std::max(1u, height / 2);
	}
}


TexturePixels readCachedTexture(const std::filesystem::path& path, size_t size)
{
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	if (file.tellg() != static_cast<std::streamoff>(size))
	{
		return {};
	}
	TexturePixels bytes(size);
	file.seekg(0);
	if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))
	{
		return {};
	}
	return bytes;
}


bool writeCachedTexture(const std::filesystem::path& path, const TexturePixels& bytes)
{
	static std::atomic<uint64_t> next_file{ 0 };
	std::filesystem::path temporary = path;
	temporary += std::format(".{}.{}.tmp", GetCurrentProcessId(), next_file.fetch_add(1, std::memory_order_relaxed));
	std::ofstream file(temporary, std::ios::binary);
	file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	file.close();
	std::error_code error;
	if (file)
	{
		std::filesystem::rename(temporary, path, error);
		if (!error)
		{
			return true;
		}
	}
	std::filesystem::remove(temporary, error);
	// Another texture job can write the same content-addressed block chain.
	return std::filesystem::file_size(path, error) == bytes.size() && !error;
}


TexturePixels compressMaterialMips(TexturePixels& rgba, uint32_t width, uint32_t height, bool srgb, EMaterialTextureCompression compression)
{
	const DXGI_FORMAT source_format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
	const DXGI_FORMAT output_format = getCompressionFormat(compression, srgb).format;
	const DirectX::TEX_COMPRESS_FLAGS flags = compression == EMaterialTextureCompression::kBC7
		? DirectX::TEX_COMPRESS_BC7_QUICK : DirectX::TEX_COMPRESS_DEFAULT;

	DirectX::TexMetadata metadata{};
	metadata.width = width;
	metadata.height = height;
	metadata.depth = 1;
	metadata.arraySize = 1;
	metadata.format = source_format;
	metadata.dimension = DirectX::TEX_DIMENSION_TEXTURE2D;

	std::array<DirectX::Image, std::bit_width(static_cast<uint32_t>(kMaxTextureDimension))> images{};
	uint8_t* pixels = rgba.data();
	for (;;)
	{
		const size_t row_pitch = static_cast<size_t>(width) * kRgbaBytes;
		const size_t slice_pitch = row_pitch * height;
		images[metadata.mipLevels++] = { width, height, source_format, row_pitch, slice_pitch, pixels };
		if (width == 1 && height == 1)
		{
			break;
		}
		pixels += slice_pitch;
		width = std::max(1u, width / 2);
		height = std::max(1u, height / 2);
	}

	DirectX::ScratchImage compressed;
	const HRESULT result = DirectX::Compress(images.data(), metadata.mipLevels, metadata, output_format, flags,
		DirectX::TEX_THRESHOLD_DEFAULT, compressed);
	if (FAILED(result))
	{
		LOG_WARNING("Assets", "DirectXTex compression failed for a {}x{} texture (HRESULT {:#x}).",
			metadata.width, metadata.height, static_cast<uint32_t>(result));
		return {};
	}

	const uint8_t* blocks = compressed.GetPixels();
	return TexturePixels(blocks, blocks + compressed.GetPixelsSize());
}


TexturePixels takeTexturePixels(LoadedTextureData& texture)
{
	if (!texture.encoded_data.empty())
	{
		int width = 0, height = 0;
		const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(stbi_load_from_memory(texture.encoded_data.data(),
			static_cast<int>(texture.encoded_data.size()), &width, &height, nullptr, STBI_rgb_alpha), stbi_image_free);
		TexturePixels{}.swap(texture.encoded_data);
		if (!pixels || width != texture.width || height != texture.height)
		{
			return {};
		}
		return TexturePixels(pixels.get(), pixels.get() + static_cast<size_t>(width) * height * kRgbaBytes);
	}
	if (texture.component_count == 4 && texture.pixel_data.size() == static_cast<size_t>(texture.width) * texture.height * kRgbaBytes)
	{
		return std::move(texture.pixel_data);
	}

	TexturePixels pixels = packTexturePixels(texture);
	TexturePixels{}.swap(texture.pixel_data);
	return pixels;
}


std::filesystem::path getNormalRgbCachePath(std::filesystem::path path)
{
	if (!path.empty())
	{
		path.replace_extension(".normal-rgb.bc3");
	}
	return path;
}


bool buildMaterialMips(MaterialTextureMips& mips, TexturePixels pixels, uint32_t width, uint32_t height, bool srgb,
	EMaterialTextureCompression compression, std::filesystem::path cache_path)
{
	if (compression == EMaterialTextureCompression::kBC5)
	{
		for (size_t blue = 2; blue < pixels.size(); blue += kRgbaBytes)
		{
			// The shader reconstructs positive Z from BC5. Preserve XYZ when the source uses the lower hemisphere.
			if (pixels[blue] < 128)
			{
				compression = EMaterialTextureCompression::kBC3;
				cache_path = getNormalRgbCachePath(std::move(cache_path));
				break;
			}
		}
	}
	appendTextureMips(pixels, width, height, srgb);
	if (compression != EMaterialTextureCompression::kNone)
	{
		if (compression == EMaterialTextureCompression::kBC1)
		{
			// BC1 can encode one-bit alpha. Force opaque blocks when the material ignores the source alpha.
			for (size_t alpha = 3; alpha < pixels.size(); alpha += kRgbaBytes)
			{
				pixels[alpha] = 255;
			}
		}
		mips.pixels = compressMaterialMips(pixels, width, height, srgb, compression);
	}
	if (mips.pixels.empty())
	{
		mips.pixels = std::move(pixels);
		return compression == EMaterialTextureCompression::kNone;
	}
	mips.compression = compression;
	return cache_path.empty() || writeCachedTexture(cache_path, mips.pixels);
}


EMaterialTextureCompression getLinearCompression(MaterialTextureUsage usage)
{
	// A shared ORM texture must retain G and B for roughness and metallic and R for occlusion.
	if (usage.metallic_roughness)
	{
		return EMaterialTextureCompression::kBC1;
	}
	return usage.normal ? EMaterialTextureCompression::kBC5 : EMaterialTextureCompression::kBC4;
}


std::filesystem::path loadCachedMips(MaterialTextureMips& mips, const std::filesystem::path& directory, std::string_view key,
	uint32_t width, uint32_t height, EMaterialTextureCompression compression, bool srgb)
{
	if (compression == EMaterialTextureCompression::kNone)
	{
		return {};
	}
	const CompressionFormat format = getCompressionFormat(compression, srgb);
	const std::filesystem::path path = directory / std::format("{}-{}{}", key, srgb ? "srgb" : "linear", format.extension);
	const size_t size = getCompressedSize(width, height, format.format);
	mips.pixels = readCachedTexture(path, size);
	if (!mips.pixels.empty())
	{
		mips.compression = compression;
	}
	else if (compression == EMaterialTextureCompression::kBC5)
	{
		mips.pixels = readCachedTexture(getNormalRgbCachePath(path), getCompressedSize(width, height, DXGI_FORMAT_BC3_UNORM));
		if (!mips.pixels.empty())
		{
			mips.compression = EMaterialTextureCompression::kBC3;
		}
	}
	return path;
}

}  // namespace


bool prepareMaterialTexture(LoadedTextureData& texture, MaterialTextureUsage usage, const std::filesystem::path& package_root,
	ETexturePreparation preparation)
{
	const bool cook = preparation == ETexturePreparation::kCook;
	if (cook && package_root.empty())
	{
		return false;
	}
	bool need_srgb = usage.srgb && texture.srgb_mips.pixels.empty();
	bool need_linear = usage.usesLinear() && texture.linear_mips.pixels.empty();
	if ((!need_srgb && !need_linear) || texture.width <= 0 || texture.height <= 0 ||
		texture.width > kMaxTextureDimension || texture.height > kMaxTextureDimension ||
		(texture.pixel_data.empty() && texture.encoded_data.empty()))
	{
		return !cook || (!need_srgb && !need_linear);
	}

	const uint32_t width = static_cast<uint32_t>(texture.width);
	const uint32_t height = static_cast<uint32_t>(texture.height);
	static const EMaterialTextureCompression local_compression = []
	{
		const auto setting = readEnvironment(L"BOREAL_TEXTURE_COMPRESSION");
		const std::wstring_view value = setting ? std::wstring_view(setting.get()) : std::wstring_view{};
		if (value == L"0")
		{
			return EMaterialTextureCompression::kNone;
		}
		return value == L"bc7" ? EMaterialTextureCompression::kBC7 : EMaterialTextureCompression::kBC1;
	}();
	const bool packaged = !package_root.empty();
	const EMaterialTextureCompression preferred_compression = packaged ? EMaterialTextureCompression::kBC1 : local_compression;
	const bool compression_enabled = preferred_compression != EMaterialTextureCompression::kNone &&
		width % kBlockWidth == 0 && height % kBlockWidth == 0;
	EMaterialTextureCompression linear_compression = compression_enabled ? getLinearCompression(usage) : EMaterialTextureCompression::kNone;
	EMaterialTextureCompression srgb_compression = EMaterialTextureCompression::kNone;
	if (compression_enabled && !usage.preserve_alpha_mask)
	{
		srgb_compression = usage.color_alpha && preferred_compression == EMaterialTextureCompression::kBC1
			? EMaterialTextureCompression::kBC3 : preferred_compression;
	}
	const bool compress_srgb = srgb_compression != EMaterialTextureCompression::kNone;
	const bool compress_linear = linear_compression != EMaterialTextureCompression::kNone;
	if (cook)
	{
		need_srgb &= compress_srgb;
		need_linear &= compress_linear;
	}
	std::filesystem::path srgb_cache;
	std::filesystem::path linear_cache;
	if ((need_srgb && compress_srgb) || (need_linear && compress_linear))
	{
		const std::filesystem::path directory = packaged ? package_root / kTextureCacheVersion : getTextureCacheDirectory();
		if (cook)
		{
			std::error_code error;
			std::filesystem::create_directories(directory, error);
			if (error)
			{
				return false;
			}
		}
		if (!directory.empty())
		{
			const bool encoded = !texture.encoded_data.empty();
			const TexturePixels& source = encoded ? texture.encoded_data : texture.pixel_data;
			const std::string key = std::format("{:016x}-{}x{}-{}-{}", hashTextureBytes(source), width, height, encoded, texture.component_count);
			if (need_srgb && compress_srgb)
			{
				srgb_cache = loadCachedMips(texture.srgb_mips, directory, key, width, height, srgb_compression, true);
				need_srgb = texture.srgb_mips.pixels.empty();
			}
			if (need_linear && compress_linear)
			{
				linear_cache = loadCachedMips(texture.linear_mips, directory, key, width, height, linear_compression, false);
				need_linear = texture.linear_mips.pixels.empty();
			}
		}
	}
	if (!need_srgb && !need_linear)
	{
		TexturePixels{}.swap(texture.encoded_data);
		TexturePixels{}.swap(texture.pixel_data);
		return true;
	}

	if (packaged && !cook)
	{
		if ((need_srgb && compress_srgb) || (need_linear && compress_linear))
		{
			LOG_WARNING("Assets", "Missing cooked BC mips for texture '{}'. Loading its source as RGBA8.", texture.uri);
		}
		srgb_compression = EMaterialTextureCompression::kNone;
		linear_compression = EMaterialTextureCompression::kNone;
		srgb_cache.clear();
		linear_cache.clear();
	}
	TexturePixels pixels = takeTexturePixels(texture);
	if (pixels.empty())
	{
		LOG_WARNING("Assets", "Could not prepare texture '{}'.", texture.uri);
		return false;
	}
	bool success = true;
	if (need_srgb)
	{
		success = buildMaterialMips(texture.srgb_mips, need_linear ? pixels : std::move(pixels), width, height, true,
			srgb_compression, std::move(srgb_cache));
	}
	if (need_linear)
	{
		success &= buildMaterialMips(texture.linear_mips, std::move(pixels), width, height, false, linear_compression, std::move(linear_cache));
	}
	return success;
}

}  // namespace asset
