#include <engine/core/asset/package.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>

#include <windows.h>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")


namespace asset {

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
constexpr uint32_t kBlock = 256 * 1024;
constexpr uint32_t kMaxIndex = 64 * 1024 * 1024;

struct Header
{
	uint32_t magic = 0x4b415042; // BPAK
	uint32_t version = 1;
	uint32_t encrypted = 0;
	uint32_t index_size = 0;
	std::array<uint8_t, 12> nonce{};
	uint32_t count = 0;
};

struct Identity
{
	Header header;
	uint64_t offset;
};

using Tag = std::array<uint8_t, 16>;
static_assert(sizeof(Header) == 32 && sizeof(Identity) == 40);


class Cipher
{
public:
	Cipher() = default;
	Cipher(const Cipher&) = delete;
	Cipher& operator=(const Cipher&) = delete;

	~Cipher()
	{
		if (key_) BCryptDestroyKey(key_);
		if (provider_) BCryptCloseAlgorithmProvider(provider_, 0);
	}

	bool initialize()
	{
		std::array<wchar_t, 32768> path{};
		const DWORD size = GetEnvironmentVariableW(L"BOREAL_PAK_KEY_FILE", path.data(), static_cast<DWORD>(path.size()));
		if (!size || size >= path.size() || !fs::path(path.data()).is_absolute()) return false;
		std::ifstream input(fs::path(path.data()), std::ios::binary | std::ios::ate);
		if (input.tellg() != 32 || BCryptOpenAlgorithmProvider(&provider_, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0 ||
			BCryptSetProperty(provider_, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
				sizeof(BCRYPT_CHAIN_MODE_GCM), 0) < 0) return false;
		std::array<uint8_t, 32> key{};
		input.seekg(0);
		const bool ok = input.read(reinterpret_cast<char*>(key.data()), key.size()) &&
			BCryptGenerateSymmetricKey(provider_, &key_, nullptr, 0, key.data(), static_cast<ULONG>(key.size()), 0) >= 0;
		SecureZeroMemory(key.data(), key.size());
		return ok;
	}

	bool process(Identity identity, Bytes& bytes, Tag& tag, bool writing) const
	{
		if (!key_)
		{
			// Plain packages detect accidental damage only.
			uint64_t sum = 14695981039346656037ull;
			for (const auto byte : bytes) sum = (sum ^ byte) * 1099511628211ull;
			Tag expected{};
			std::memcpy(expected.data(), &sum, sizeof(sum));
			if (writing) tag = expected;
			return tag == expected;
		}
		auto nonce = identity.header.nonce;
		// A fresh random base per package, distinct record offsets within the package.
		for (size_t i = 0; i < 8; ++i) nonce[i] ^= static_cast<uint8_t>(identity.offset >> (i * 8));
		BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth;
		BCRYPT_INIT_AUTH_MODE_INFO(auth);
		auth.pbNonce = nonce.data();
		auth.cbNonce = static_cast<ULONG>(nonce.size());
		auth.pbTag = tag.data();
		auth.cbTag = static_cast<ULONG>(tag.size());
		auth.pbAuthData = reinterpret_cast<PUCHAR>(&identity);
		auth.cbAuthData = sizeof(identity);
		ULONG result = 0;
		const auto length = static_cast<ULONG>(bytes.size());
		const auto operation = writing ? BCryptEncrypt : BCryptDecrypt;
		return operation(key_, bytes.data(), length, &auth, nullptr, 0, bytes.data(), length, &result, 0) >= 0 && result == length;
	}

private:
	BCRYPT_ALG_HANDLE provider_ = nullptr;
	BCRYPT_KEY_HANDLE key_ = nullptr;
};


bool validPath(const fs::path& path, bool allow_legacy_lods = false)
{
	if (path.empty() || path.has_root_path() || path.native().find_first_of(L":") != std::wstring::npos ||
		path.native().find(L'\0') != std::wstring::npos) return false;
	for (const auto& part : path)
	{
		if (part.empty() || part == "." || part == "..") return false;
	}
	const auto ext = path.extension();
	return ext == ".bmesh" || ext == ".bmat" || ext == ".btex" || ext == ".bscene" || (allow_legacy_lods && ext == ".lod");
}


uint64_t storedSize(uint64_t size)
{
	return size + (1 + (size - 1) / kBlock) * sizeof(Tag);
}

}  // namespace


struct Package::Storage
{
	Header header;
	Cipher cipher;
	std::ifstream file;
	std::mutex lock;

	bool read(uint64_t offset, size_t size, Bytes& bytes)
	{
		Tag tag{};
		bytes.resize(size);
		{
			std::lock_guard guard(lock);
			file.seekg(offset);
			if (!file.read(reinterpret_cast<char*>(tag.data()), tag.size()) ||
				!file.read(reinterpret_cast<char*>(bytes.data()), size)) return false;
		}
		return cipher.process({ header, offset }, bytes, tag, false);
	}
};


bool Package::required(const fs::path& root)
{
	std::error_code ec;
	return fs::exists(root / kPackageName, ec) || fs::exists(root / ".pak-required", ec);
}


bool Package::create(const fs::path& root, const fs::path& output, bool encrypt)
{
	std::error_code ec;
	Header header;
	header.encrypted = encrypt;
	Cipher cipher;
	if (encrypt && (!cipher.initialize() || BCryptGenRandom(nullptr, header.nonce.data(),
		static_cast<ULONG>(header.nonce.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)) return false;
	std::map<fs::path, uint64_t> files;
	for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
	{
		if (it->is_symlink(ec)) return false;
		if (!it->is_regular_file(ec)) continue;
		const auto relative = it->path().lexically_relative(root);
		if (!validPath(relative)) continue;
		const auto size = it->file_size(ec);
		if (ec || !size || size > (1ull << 34)) return false;
		files.emplace(relative, size);
	}
	if (ec || files.empty() || files.size() > 1000000) return false;
	header.count = static_cast<uint32_t>(files.size());
	Bytes index;
	for (const auto& [relative, size] : files)
	{
		const auto name = relative.generic_u8string();
		if (name.size() > 4096) return false;
		const auto length = static_cast<uint32_t>(name.size());
		const auto start = index.size();
		index.resize(start + 12 + length);
		if (index.size() > kMaxIndex) return false;
		std::memcpy(index.data() + start, &size, 8);
		std::memcpy(index.data() + start + 8, &length, 4);
		std::memcpy(index.data() + start + 12, name.data(), length);
	}
	header.index_size = static_cast<uint32_t>(index.size());
	if (fs::exists(output, ec) || ec) return false;
	std::ofstream stream(output, std::ios::binary);
	stream.write(reinterpret_cast<const char*>(&header), sizeof(header));
	const auto write = [&](Bytes& payload)
	{
		Tag tag{};
		const auto offset = static_cast<uint64_t>(stream.tellp());
		return cipher.process({ header, offset }, payload, tag, true) &&
			stream.write(reinterpret_cast<const char*>(tag.data()), tag.size()) &&
			stream.write(reinterpret_cast<const char*>(payload.data()), payload.size());
	};
	if (!write(index)) return false;
	Bytes buffer;
	for (const auto& [relative, size] : files)
	{
		std::ifstream input(root / relative, std::ios::binary);
		for (uint64_t pos = 0; pos < size; pos += kBlock)
		{
			buffer.resize(std::min<uint64_t>(size - pos, kBlock));
			if (!input.read(reinterpret_cast<char*>(buffer.data()), buffer.size()) || !write(buffer)) return false;
		}
	}
	stream.close();
	return stream.good();
}


std::shared_ptr<const Package> Package::open(const fs::path& path)
{
	static std::mutex lock;
	static std::map<fs::path, std::weak_ptr<const Package>> mounts;
	std::lock_guard guard(lock);
	if (auto mounted = mounts[path].lock()) return mounted;
	auto package = std::make_shared<Package>();
	auto& storage = *(package->storage_ = std::make_shared<Storage>());
	auto& header = storage.header;
	storage.file.open(path, std::ios::binary | std::ios::ate);
	const std::streamoff length = storage.file.tellg();
	if (length < static_cast<std::streamoff>(sizeof(Header) + sizeof(Tag))) return {};
	storage.file.seekg(0);
	if (!storage.file.read(reinterpret_cast<char*>(&header), sizeof(header)) || header.magic != Header{}.magic ||
		header.version != 1 || header.encrypted > 1 || !header.count || header.count > 1000000 ||
		!header.index_size || header.index_size > kMaxIndex || (header.encrypted && !storage.cipher.initialize())) return {};
	if (!header.encrypted && GetEnvironmentVariableW(L"BOREAL_PAK_REQUIRE_ENCRYPTION", nullptr, 0)) return {};
	Bytes index;
	if (!storage.read(sizeof(Header), header.index_size, index)) return {};
	uint64_t next = sizeof(Header) + sizeof(Tag) + index.size();
	size_t cursor = 0;
	for (uint32_t i = 0; i < header.count; ++i)
	{
		if (index.size() - cursor < 12) return {};
		uint64_t size;
		uint32_t count;
		std::memcpy(&size, index.data() + cursor, 8);
		std::memcpy(&count, index.data() + cursor + 8, 4);
		cursor += 12;
		if (!count || count > 4096 || count > index.size() - cursor || !size || size > (1ull << 34)) return {};
		const auto* start = reinterpret_cast<const char*>(index.data() + cursor);
		std::wstring name(count, L'\0');
		const int capacity = static_cast<int>(count);
		const int length_utf16 = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, start, capacity, name.data(), capacity);
		if (!length_utf16) return {};
		name.resize(length_utf16);
		const fs::path relative(std::move(name));
		if (!validPath(relative, true) || !package->entries_.emplace(relative, PackageEntry{ next, size }).second) return {};
		cursor += count;
		next += storedSize(size);
	}
	if (cursor != index.size() || next != static_cast<uint64_t>(length)) return {};
	mounts[path] = package;
	return package;
}


void AssetInput::open(const fs::path& path)
{
	*this = {};
	for (auto parent = path.parent_path(); !parent.empty(); parent = parent.parent_path())
	{
		if (parent.filename() == kPackageName)
		{
			package_ = Package::open(parent);
			if (!package_) return;
			const auto it = package_->entries().find(path.lexically_relative(parent));
			if (it == package_->entries().end()) return;
			offset_ = it->second.offset;
			length_ = it->second.size;
			return;
		}
		if (parent == parent.root_path()) break;
	}
	file_.open(path, std::ios::binary | std::ios::ate);
	if (file_) length_ = file_.tellg();
}


bool AssetInput::read(char* output, size_t size)
{
	if (length_ < 0 || position_ > uint64_t(length_) || size > uint64_t(length_) - position_) return false;
	if (!package_)
	{
		file_.seekg(position_);
		position_ += size;
		return static_cast<bool>(file_.read(output, size));
	}
	while (size)
	{
		const uint64_t block = position_ / kBlock;
		const uint64_t offset = offset_ + block * (kBlock + sizeof(Tag));
		if (cached_offset_ != offset)
		{
			cached_offset_ = UINT64_MAX;
			const auto length = std::min<uint64_t>(kBlock, uint64_t(length_) - block * kBlock);
			if (!package_->storage_->read(offset, length, cache_)) return false;
			cached_offset_ = offset;
		}
		const auto count = std::min<size_t>(size, cache_.size() - position_ % kBlock);
		std::memcpy(output, cache_.data() + position_ % kBlock, count);
		position_ += count;
		output += count;
		size -= count;
	}
	return true;
}

}  // namespace asset
