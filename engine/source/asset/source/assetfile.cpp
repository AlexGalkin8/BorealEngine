#include "assetfile.hpp"

#include <atomic>
#include <bit>
#include <format>
#include <type_traits>

#include <windows.h>


namespace asset::file {

namespace {

static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Header) == 48 && std::has_unique_object_representations_v<Header>);
struct LegacyChunk
{
	uint32_t type;
	uint32_t index;
	uint64_t offset;
	uint64_t size;
	uint64_t checksum;
};

static_assert(sizeof(LegacyChunk) == 32 && std::has_unique_object_representations_v<LegacyChunk>);
static_assert(sizeof(Chunk) == 48 && std::has_unique_object_representations_v<Chunk>);
constexpr uint32_t kMaxChunks = 4096;


uint64_t checksum(std::span<const std::byte> bytes, uint64_t hash = 14695981039346656037ull)
{
	for (const auto byte : bytes)
	{
		hash = (hash ^ std::to_integer<uint8_t>(byte)) * 1099511628211ull;
	}
	return hash;
}


template<typename T>
uint64_t directoryChecksum(Header header, const std::vector<T>& chunks)
{
	header.checksum = 0;
	return checksum(std::as_bytes(std::span(chunks)), checksum(std::as_bytes(std::span(&header, 1))));
}

}  // namespace


bool Reader::open(const std::filesystem::path& path, uint32_t type, uint32_t schema, uint32_t legacy_schema)
{
	stream_.open(path);
	const std::streamoff length = stream_.size();
	if (length < static_cast<std::streamoff>(sizeof(Header)))
	{
		return false;
	}
	stream_.seekg(0);
	if (!stream_.read(reinterpret_cast<char*>(&header_), sizeof(header_)) || header_.magic != Header{}.magic ||
		(header_.version != 1 && header_.version != Header{}.version) || header_.type != type ||
		(header_.schema != schema && (!legacy_schema || header_.schema != legacy_schema)) ||
		!header_.guid.isValid() || !header_.count || header_.count > kMaxChunks)
	{
		return false;
	}

	const size_t table_size = header_.count * (header_.version == 1 ? sizeof(LegacyChunk) : sizeof(Chunk));
	if (header_.version == 1)
	{
		std::vector<LegacyChunk> legacy(header_.count);
		if (!stream_.read(reinterpret_cast<char*>(legacy.data()), table_size) || header_.checksum != directoryChecksum(header_, legacy))
		{
			return false;
		}
		for (const auto& old : legacy)
		{
			chunks_.push_back({ old.type, old.index, old.offset, old.size, old.size, old.checksum, ECodec::kStore, EChunkFlags::kNone });
		}
	}
	else
	{
		chunks_.resize(header_.count);
		if (!stream_.read(reinterpret_cast<char*>(chunks_.data()), table_size) || header_.checksum != directoryChecksum(header_, chunks_))
		{
			return false;
		}
	}

	// Require canonical packing. Check the remaining range before adding an untrusted size.
	uint64_t next = sizeof(Header) + table_size;
	for (const auto& chunk : chunks_)
	{
		if (chunk.offset != next || !chunk.stored || next > uint64_t(length) || chunk.stored > uint64_t(length) - next ||
			chunk.codec > ECodec::kZstd || chunk.flags > EChunkFlags::kEditorOnly ||
			(chunk.codec == ECodec::kStore ? chunk.stored != chunk.size : chunk.stored >= chunk.size))
		{
			return false;
		}
		next += chunk.stored;
	}
	return next == uint64_t(length);
}


bool Reader::read(size_t index, std::span<std::byte> output)
{
	if (index >= chunks_.size() || chunks_[index].size != output.size())
	{
		return false;
	}
	const auto& chunk = chunks_[index];
	stream_.seekg(chunk.offset);
	if (chunk.codec == ECodec::kStore)
	{
		return stream_.read(reinterpret_cast<char*>(output.data()), output.size()) && checksum(output) == chunk.checksum;
	}
	std::vector<std::byte> encoded(chunk.stored);
	return stream_.read(reinterpret_cast<char*>(encoded.data()), encoded.size()) && decompress(chunk.codec, encoded, output) &&
		checksum(output) == chunk.checksum;
}


bool write(const std::filesystem::path& path, AssetId id, uint32_t type, uint32_t schema, std::span<const Block> blocks)
{
	if (!id.isValid() || blocks.empty() || blocks.size() > kMaxChunks)
	{
		return false;
	}
	Header header;
	header.type = type;
	header.schema = schema;
	header.guid = id.guid;
	header.sub_id = id.sub_id;
	header.count = static_cast<uint32_t>(blocks.size());
	for (const auto& block : blocks)
	{
		if (block.bytes.empty()) return false;
	}
	std::error_code error;
	if (path.has_parent_path())
	{
		std::filesystem::create_directories(path.parent_path(), error);
		if (error)
		{
			return false;
		}
	}
	static std::atomic<uint64_t> serial{ 0 };
	auto temporary = path;
	temporary += std::format(".{}.{}.tmp", GetCurrentProcessId(), serial.fetch_add(1, std::memory_order_relaxed));
	std::ofstream stream(temporary, std::ios::binary);
	// Reserve the directory and encode one block at a time to bound scratch memory.
	std::vector<Chunk> chunks;
	uint64_t offset = sizeof(Header) + blocks.size() * sizeof(Chunk);
	stream.seekp(offset);
	for (const auto& block : blocks)
	{
		const auto encoded = compress(block.bytes, block.policy);
		const std::span<const std::byte> bytes = encoded.codec == ECodec::kStore ? block.bytes : std::span(encoded.bytes);
		if (!stream.write(reinterpret_cast<const char*>(bytes.data()), bytes.size())) break;
		chunks.push_back({ block.type, block.index, offset, bytes.size(), block.bytes.size(), checksum(block.bytes), encoded.codec, block.flags });
		offset += bytes.size();
	}
	header.checksum = directoryChecksum(header, chunks);
	stream.seekp(0);
	stream.write(reinterpret_cast<const char*>(&header), sizeof(header));
	stream.write(reinterpret_cast<const char*>(chunks.data()), chunks.size() * sizeof(Chunk));
	stream.close();
	if (stream && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
	{
		return true;
	}
	std::filesystem::remove(temporary, error);
	return false;
}

}  // namespace asset::file
