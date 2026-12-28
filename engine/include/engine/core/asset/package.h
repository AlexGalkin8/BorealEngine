#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <span>
#include <vector>


namespace asset {

inline constexpr auto kPackageName = L"content.pak";

struct PackageEntry
{
	uint64_t offset;
	uint64_t size;
};

class Package
{
public:
	static std::shared_ptr<const Package> open(const std::filesystem::path& path);
	static bool create(const std::filesystem::path& products, const std::filesystem::path& output, bool encrypt);
	static bool required(const std::filesystem::path& root);
	const auto& entries() const { return entries_; }

private:
	struct Storage;
	std::shared_ptr<Storage> storage_;
	std::map<std::filesystem::path, PackageEntry> entries_;
	friend class AssetInput;
};

// A path below content.pak is virtual and can only be served by that archive.
class AssetInput
{
public:
	AssetInput() = default;
	explicit AssetInput(const std::filesystem::path& path) { open(path); }
	void open(const std::filesystem::path& path);
	std::streamoff size() const { return length_; }
	void seekg(uint64_t position) { position_ = position; }
	bool read(char* output, size_t size);

private:
	std::ifstream file_;
	std::shared_ptr<const Package> package_;
	std::streamoff length_ = -1;
	uint64_t offset_ = 0;
	uint64_t position_ = 0;
	uint64_t cached_offset_ = UINT64_MAX;
	std::vector<uint8_t> cache_;
};

}  // namespace asset
