#include "textureassetformat.hpp"

#include <algorithm>
#include <bit>
#include <type_traits>


namespace asset {

namespace {

using Compression = EMaterialTextureCompression;
constexpr uint32_t kTexture = 1;
constexpr uint32_t kTextureVersion = 1;
constexpr uint32_t kDescription = 1;
constexpr uint32_t kMip = 2;
constexpr uint32_t kEditorMetadata = 3;
constexpr size_t kMaxMetadata = 64 * 1024;

struct Description
{
	uint32_t width;
	uint32_t height;
	uint32_t channels;
	uint32_t format;
	uint32_t srgb;
	uint32_t levels;
};

static_assert(sizeof(Description) == 24 && std::has_unique_object_representations_v<Description>);

struct Format
{
	uint32_t code;
	Compression compression;
	uint32_t block_bytes;
};

constexpr Format kFormats[] = {
	{ 0, Compression::kNone, 0 },
	{ 1, Compression::kBC1, 8 },
	{ 3, Compression::kBC3, 16 },
	{ 4, Compression::kBC4, 8 },
	{ 5, Compression::kBC5, 16 },
	{ 7, Compression::kBC7, 16 },
};


bool validate(const Description& desc, const Format& format)
{
	if (!desc.width || !desc.height || desc.width > 16384 || desc.height > 16384 ||
		desc.channels < 1 || desc.channels > 4 || desc.srgb > 1 || desc.levels != std::bit_width(std::max(desc.width, desc.height)))
	{
		return false;
	}
	if (format.block_bytes && (desc.width % 4 || desc.height % 4))
	{
		return false;
	}
	return !desc.srgb || (format.compression != Compression::kBC4 && format.compression != Compression::kBC5);
}


size_t mipSize(const Description& desc, const Format& format, uint32_t level)
{
	const size_t width = std::max(1u, desc.width >> level);
	const size_t height = std::max(1u, desc.height >> level);
	return format.block_bytes ? ((width + 3) / 4) * ((height + 3) / 4) * format.block_bytes : width * height * 4;
}


}  // namespace


std::optional<TextureAssetInfo> file::openTexture(Reader& reader, const std::filesystem::path& path)
{
	Description desc{};
	if (!reader.open(path, kTexture, kTextureVersion) || reader.chunks()[0].type != kDescription || reader.chunks()[0].index != 0 ||
		reader.chunks()[0].flags != file::EChunkFlags::kNone || reader.chunks()[0].codec != file::ECodec::kStore ||
		!reader.read(0, std::as_writable_bytes(std::span(&desc, 1))))
	{
		return {};
	}
	const auto format = std::ranges::find(kFormats, desc.format, &Format::code);
	const auto& last = reader.chunks().back();
	const bool editor = last.type == kEditorMetadata;
	if (editor && (reader.version() < 2 || last.index || last.flags != EChunkFlags::kEditorOnly ||
		last.codec != ECodec::kStore || last.size > kMaxMetadata))
	{
		return {};
	}
	if (format == std::end(kFormats) || !validate(desc, *format) || reader.chunks().size() != desc.levels + 1 + editor)
	{
		return {};
	}
	for (uint32_t i = 0; i < desc.levels; ++i)
	{
		const auto& chunk = reader.chunks()[i + 1];
		if (chunk.type != kMip || chunk.index != i || chunk.flags != EChunkFlags::kNone || chunk.size != mipSize(desc, *format, i))
		{
			return {};
		}
	}
	return TextureAssetInfo{ reader.id(), desc.width, desc.height, desc.levels, desc.channels, format->compression, desc.srgb != 0,
		reader.version(), editor };
}


std::optional<TextureAssetInfo> inspectTextureAsset(const std::filesystem::path& path)
{
	file::Reader reader;
	return openTexture(reader, path);
}


std::optional<std::string> readTextureMetadata(const std::filesystem::path& path, AssetId expected)
{
	file::Reader reader;
	const auto info = openTexture(reader, path);
	if (!info || info->id != expected || !info->has_editor_data)
	{
		return {};
	}
	std::string text(reader.chunks().back().size, '\0');
	if (!reader.read(reader.chunks().size() - 1, std::as_writable_bytes(std::span(text)))) return {};
	return text;
}


bool writeTextureAsset(const std::filesystem::path& path, AssetId id, const LoadedTextureData& texture, const TextureBuildOptions& options)
{
	const bool srgb = !texture.srgb_mips.pixels.empty();
	const bool linear = !texture.linear_mips.pixels.empty();
	if (srgb == linear || _wcsicmp(path.extension().c_str(), L".btex") != 0)
	{
		return false;
	}
	const auto& mips = srgb ? texture.srgb_mips : texture.linear_mips;
	const auto format = std::ranges::find(kFormats, mips.compression, &Format::compression);
	if (format == std::end(kFormats))
	{
		return false;
	}
	const auto width = static_cast<uint32_t>(texture.width);
	const auto height = static_cast<uint32_t>(texture.height);
	const Description desc{ width, height, static_cast<uint32_t>(texture.component_count), format->code, srgb,
		static_cast<uint32_t>(std::bit_width(std::max(width, height))) };
	if (!validate(desc, *format))
	{
		return false;
	}
	std::vector<file::Block> blocks{ { kDescription, 0, std::as_bytes(std::span(&desc, 1)) } };
	auto bytes = std::as_bytes(std::span(mips.pixels));
	for (uint32_t level = 0; level < desc.levels; ++level)
	{
		const size_t size = mipSize(desc, *format, level);
		if (bytes.size() < size)
		{
			return false;
		}
		blocks.push_back({ kMip, level, bytes.first(size), options.policy });
		bytes = bytes.subspan(size);
	}
	if (options.editor_metadata)
	{
		const auto& text = *options.editor_metadata;
		if (text.empty() || text.size() > kMaxMetadata) return false;
		blocks.push_back({ kEditorMetadata, 0, std::as_bytes(std::span(text)), ECompressionPolicy::kStore, file::EChunkFlags::kEditorOnly });
	}
	return bytes.empty() && file::write(path, id, kTexture, kTextureVersion, blocks);
}

}  // namespace asset
