#pragma once

#include <engine/asset/assetid.h>

#include "compression.hpp"

#include <filesystem>
#include <engine/core/asset/package.h>
#include <span>
#include <vector>


namespace asset::file {

// Fixed little-endian wire records. IDs are independent of engine enum ordinals.
struct Header
{
	uint32_t magic = 0x54534142; // BAST
	uint32_t version = 2;
	uint32_t type = 0;
	uint32_t schema = 0;
	Guid guid;
	uint32_t sub_id = 0;
	uint32_t count = 0;
	uint64_t checksum = 0;
};

enum class EChunkFlags : uint32_t
{
	kNone = 0,
	kEditorOnly = 1,
};

struct Chunk
{
	uint32_t type;
	uint32_t index;
	uint64_t offset;
	uint64_t stored;
	uint64_t size;
	uint64_t checksum;
	ECodec codec;
	EChunkFlags flags;
};

struct Block
{
	uint32_t type;
	uint32_t index;
	std::span<const std::byte> bytes;
	ECompressionPolicy policy = ECompressionPolicy::kStore;
	EChunkFlags flags = EChunkFlags::kNone;
};

class Reader
{
public:
	bool open(const std::filesystem::path& path, uint32_t type, uint32_t schema, uint32_t legacy_schema = 0);
	uint32_t schema() const { return header_.schema; }
	uint32_t version() const { return header_.version; }
	AssetId id() const { return { header_.guid, header_.sub_id }; }
	std::span<const Chunk> chunks() const { return chunks_; }
	bool read(size_t index, std::span<std::byte> output);

private:
	AssetInput stream_;
	Header header_;
	std::vector<Chunk> chunks_;
};

bool write(const std::filesystem::path& path, AssetId id, uint32_t type, uint32_t schema, std::span<const Block> blocks);

}  // namespace asset::file
