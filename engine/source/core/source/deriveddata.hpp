#pragma once

#include <array>
#include <atomic>
#include <mutex>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <engine/core/asset/package.h>
#include <span>

#include <windows.h>


namespace asset::derived {

using Block = std::span<const std::byte>;

struct Header
{
	uint32_t magic = 0x43444442; // BDDC
	uint32_t version = 1;
	uint64_t key = 0;
	uint64_t size = 0;
	uint64_t checksum = 14695981039346656037ull;

	void append(Block block)
	{
		size += block.size();
		for (const auto value : block)
		{
			checksum = (checksum ^ std::to_integer<uint8_t>(value)) * 1099511628211ull;
		}
	}

	bool operator==(const Header&) const = default;
};

static_assert(sizeof(Header) == 32);


// The filename encodes the content key and variant. Include the recipe directory to reject misplaced files.
inline Header makeHeader(const std::filesystem::path& path)
{
	const auto key = (path.parent_path().filename() / path.filename()).generic_u8string();
	Header hash;
	hash.append(std::as_bytes(std::span(key)));
	return Header{ .key = hash.checksum };
}


// Multiple primitives may resolve to the same derived file. Serialize only that key's
// lookup, generation and publication. Unrelated jobs can still run concurrently.
inline std::unique_lock<std::mutex> lockKey(const std::filesystem::path& path)
{
	static std::array<std::mutex, 256> locks;
	if (path.empty())
	{
		return {};
	}
	return std::unique_lock(locks[std::filesystem::hash_value(path) % locks.size()]);
}


class Reader
{
public:
	explicit Reader(const std::filesystem::path& path)
		: file_(path), actual_(makeHeader(path))
	{
		const auto size = file_.size();
		if (size < static_cast<std::streamoff>(sizeof(Header)))
		{
			return;
		}
		file_.seekg(0);
		valid_ = file_.read(reinterpret_cast<char*>(&stored_), sizeof(Header)) &&
			stored_.magic == actual_.magic && stored_.version == actual_.version && stored_.key == actual_.key &&
			stored_.size == static_cast<uint64_t>(size) - sizeof(Header);
	}

	bool read(std::span<std::byte> block)
	{
		if (!valid_ || block.size() > stored_.size - actual_.size ||
			!file_.read(reinterpret_cast<char*>(block.data()), block.size()))
		{
			return false;
		}
		actual_.append(block);
		return true;
	}

	bool complete() const { return valid_ && actual_ == stored_; }
	bool expects(size_t size) const { return valid_ && stored_.size == size; }

private:
	AssetInput file_;
	Header actual_;
	Header stored_;
	bool valid_ = false;
};


inline bool write(const std::filesystem::path& path, std::span<const Block> blocks)
{
	std::error_code ec;
	std::filesystem::create_directories(path.parent_path(), ec);
	if (ec)
	{
		return false;
	}
	static std::atomic<uint64_t> serial{ 0 };
	auto temporary = path;
	temporary += std::format(".{}.{}.tmp", GetCurrentProcessId(), serial.fetch_add(1, std::memory_order_relaxed));
	Header header = makeHeader(path);
	for (Block block : blocks)
	{
		header.append(block);
	}
	std::ofstream file(temporary, std::ios::binary);
	file.write(reinterpret_cast<const char*>(&header), sizeof(header));
	for (Block block : blocks)
	{
		if (!block.empty())
		{
			file.write(reinterpret_cast<const char*>(block.data()), block.size());
		}
	}
	file.close();
	if (file && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
	{
		return true;
	}
	std::filesystem::remove(temporary, ec);
	return false;
}

}  // namespace asset::derived
