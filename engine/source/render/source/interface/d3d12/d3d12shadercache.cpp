#include "d3d12shadercache.hpp"

#include <engine/core/utility/log.h>

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <utility>


namespace render {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr size_t kMaxEntryBytes = 64 * 1024 * 1024;
constexpr size_t kMaxIncludes = 4096;
constexpr std::string_view kMagic = "BorealDXIL01";

uint64_t elapsedUs(Clock::time_point start)
{
	return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
}

uint64_t hashBytes(std::string_view bytes)
{
	uint64_t result = 14695981039346656037ull;
	for (unsigned char c : bytes)
	{
		result = (result ^ c) * 1099511628211ull;
	}
	return result;
}

std::wstring environment(const wchar_t* name)
{
	wchar_t* value = nullptr;
	_wdupenv_s(&value, nullptr, name);
	std::wstring result = value ? value : L"";
	std::free(value);
	return result;
}

fs::path cacheDirectory(bool clear)
{
	fs::path root = environment(L"BOREAL_SHADER_CACHE_DIR");
	if (root.empty())
	{
		root = environment(L"LOCALAPPDATA");
		if (root.empty())
		{
			return {};
		}
		root /= L"BorealEngine/cache/shaders";
	}
	root /= L"dxil-v1";
	std::error_code error;
	fs::create_directories(root, error);
	if (error)
	{
		return {};
	}
	if (clear)
	{
		// Only remove entries produced by this schema, even when the user overrides the root.
		for (fs::directory_iterator it(root, error); !error && it != fs::directory_iterator{}; it.increment(error))
		{
			const auto& path = it->path();
			const auto stem = path.stem().wstring();
			if (path.extension() == L".bdxil" && stem.size() == 16 &&
				stem.find_first_not_of(L"0123456789abcdef") == stem.npos && it->is_regular_file(error))
			{
				fs::remove(path, error);
			}
		}
		if (error)
		{
			LOG_WARNING("ShaderCache", "Could not clear all DXIL entries.");
		}
	}
	return root;
}

// Windows-only format. Store lengths explicitly and never deserialize native structs or pointers.
void appendNumber(std::string& bytes, uint64_t value)
{
	bytes.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

void appendText(std::string& bytes, std::wstring_view text)
{
	appendNumber(bytes, text.size());
	bytes.append(reinterpret_cast<const char*>(text.data()), text.size() * sizeof(wchar_t));
}

bool takeNumber(std::string_view& bytes, uint64_t& value)
{
	if (bytes.size() < sizeof(value))
	{
		return false;
	}
	std::memcpy(&value, bytes.data(), sizeof(value));
	bytes.remove_prefix(sizeof(value));
	return true;
}

bool takeText(std::string_view& bytes, std::wstring& text)
{
	uint64_t count = 0;
	if (!takeNumber(bytes, count) || !count || count > 32768 || count > bytes.size() / sizeof(wchar_t))
	{
		return false;
	}
	text.resize(count);
	std::memcpy(text.data(), bytes.data(), count * sizeof(wchar_t));
	bytes.remove_prefix(count * sizeof(wchar_t));
	return text.find(L'\0') == text.npos;
}

}  // namespace


D3D12ShaderCache::D3D12ShaderCache(const ShaderSourceResolver& resolver, const fs::path& compiler, const fs::path& validator)
	: resolver_(resolver)
{
	const auto mode = environment(L"BOREAL_SHADER_CACHE");
	bypass_ = mode == L"off";
	if (bypass_)
	{
		return;
	}
	const auto dxc = ShaderSourceResolver::fingerprint(compiler);
	const auto dxil = ShaderSourceResolver::fingerprint(validator);
	if (dxc && dxil)
	{
		appendNumber(toolchain_, *dxc);
		appendNumber(toolchain_, *dxil);
		directory_ = cacheDirectory(mode == L"clear");
	}
	if (directory_.empty())
	{
		LOG_WARNING("ShaderCache", "Using memory only. Check the shader cache directory and DXC runtime files.");
	}
}


D3D12ShaderCache::~D3D12ShaderCache()
{
#ifndef BOREAL_DEPLOY
	uint64_t unique = 0;
	for (const auto& bucket : buckets_)
	{
		unique += bucket.requests.size();
	}
	uint64_t disk_bytes = 0;
	if (!directory_.empty())
	{
		std::error_code error;
		for (fs::directory_iterator it(directory_, error); !error && it != fs::directory_iterator{}; it.increment(error))
		{
			if (it->path().extension() == L".bdxil")
			{
				const auto size = it->file_size(error);
				if (!error)
				{
					disk_bytes += size;
				}
			}
		}
	}
	LOG_INFO("ShaderCache", "requests={} unique={} memory={} disk={} compiled={} stale={} corrupt={} write_errors={} "
		"DXC={:.2f}ms lookup={:.2f}ms write={:.2f}ms compiled_bytes={} disk_bytes={}",
		memory_hits_ + disk_hits_ + misses_, unique, memory_hits_.load(), disk_hits_.load(), misses_.load(), stale_.load(),
		corrupt_.load(), write_failures_.load(), compile_us_.load() / 1000.0, lookup_us_.load() / 1000.0,
		write_us_.load() / 1000.0, compiled_bytes_.load(), disk_bytes);
#endif
}


bool D3D12ShaderCache::current(Artifact& artifact) const
{
	std::string text;
	std::string error;
	for (auto& saved : artifact.includes)
	{
		ShaderDependency now;
		resolver_.loadInclude(saved.logical_name, now, text, error);
		if (now.path.empty() || now.fingerprint != saved.fingerprint)
		{
			return false;
		}
		// A disk entry can be reused from a different checkout. Reload watches the current physical file.
		saved.path = std::move(now.path);
	}
	return true;
}


bool D3D12ShaderCache::read(const fs::path& path, const std::string& key, Artifact& artifact) const
{
	std::ifstream input(path, std::ios::binary | std::ios::ate);
	const std::streamoff size = input.tellg();
	if (size <= 0 || size > static_cast<std::streamoff>(kMaxEntryBytes))
	{
		return false;
	}
	std::string data(static_cast<size_t>(size), '\0');
	input.seekg(0);
	if (!input.read(data.data(), size))
	{
		return false;
	}
	std::string_view bytes(data);
	uint64_t checksum = 0;
	uint64_t count = 0;
	if (!takeNumber(bytes, checksum) || hashBytes(bytes) != checksum || !bytes.starts_with(kMagic))
	{
		return false;
	}
	bytes.remove_prefix(kMagic.size());
	uint64_t key_size = 0;
	if (!takeNumber(bytes, key_size) || key_size != key.size() || !bytes.starts_with(key))
	{
		return false;
	}
	bytes.remove_prefix(key.size());
	if (!takeNumber(bytes, artifact.source_hash) || !takeNumber(bytes, count) || count > kMaxIncludes)
	{
		return false;
	}
	artifact.includes.resize(count);
	for (auto& include : artifact.includes)
	{
		uint64_t present = 0;
		uint64_t digest = 0;
		if (!takeText(bytes, include.logical_name) || !takeNumber(bytes, present) || present > 1 || !takeNumber(bytes, digest))
		{
			return false;
		}
		if (present)
		{
			include.fingerprint = digest;
		}
	}
	uint64_t dxil_hash = 0;
	uint64_t length = 0;
	if (!takeNumber(bytes, dxil_hash) || !takeNumber(bytes, length) || length != bytes.size() ||
		!bytes.starts_with("DXBC") || hashBytes(bytes) != dxil_hash)
	{
		return false;
	}
	artifact.dxil.assign(bytes.begin(), bytes.end());
	return true;
}


bool D3D12ShaderCache::write(const fs::path& path, const std::string& key, const Artifact& artifact) const
{
	if (artifact.includes.size() > kMaxIncludes || artifact.dxil.size() > kMaxEntryBytes)
	{
		return false;
	}
	std::string data(kMagic);
	appendNumber(data, key.size());
	data += key;
	appendNumber(data, artifact.source_hash);
	appendNumber(data, artifact.includes.size());
	for (const auto& include : artifact.includes)
	{
		appendText(data, include.logical_name);
		appendNumber(data, include.fingerprint.has_value());
		appendNumber(data, include.fingerprint.value_or(0));
	}
	const std::string_view dxil(reinterpret_cast<const char*>(artifact.dxil.data()), artifact.dxil.size());
	appendNumber(data, hashBytes(dxil));
	appendNumber(data, dxil.size());
	data += dxil;
	if (data.size() + sizeof(uint64_t) > kMaxEntryBytes)
	{
		return false;
	}
	const auto checksum = hashBytes(data);
	auto temp = path;
	temp += std::format(L".{}.{}.tmp", GetCurrentProcessId(), GetCurrentThreadId());
	std::ofstream output(temp, std::ios::binary | std::ios::trunc);
	output.write(reinterpret_cast<const char*>(&checksum), sizeof(checksum));
	output.write(data.data(), data.size());
	output.close();
	if (output && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
	{
		return true;
	}
	std::error_code ignored;
	fs::remove(temp, ignored);
	return false;
}


D3D12ShaderCache::Bytecode D3D12ShaderCache::getOrCompile(const ShaderDependency& source,
	std::span<const wchar_t* const> arguments, ShaderDependencies* dependencies, const Compile& compile)
{
	const auto start = Clock::now();
	std::string key = toolchain_;
	// Content belongs to the manifest. A source edit replaces the same logical slot.
	for (const auto* arg : arguments)
	{
		appendText(key, arg);
	}
	const auto id = hashBytes(key);
	auto& bucket = buckets_[id % buckets_.size()];
	std::lock_guard lock(bucket.mutex);
	bucket.requests.insert(id);
	const auto publish = [&](const Artifact& artifact)
	{
		if (dependencies)
		{
			dependencies->insert(dependencies->end(), artifact.includes.begin(), artifact.includes.end());
		}
	};

	fs::path path;
	if (!bypass_)
	{
		if (!directory_.empty())
		{
			path = directory_ / std::format(L"{:016x}.bdxil", id);
		}
		auto it = bucket.artifacts.find(key);
		const bool memory = it != bucket.artifacts.end();
		std::error_code error;
		if (!memory && !path.empty() && fs::is_regular_file(path, error))
		{
			Artifact disk;
			if (read(path, key, disk))
			{
				it = bucket.artifacts.emplace(key, std::move(disk)).first;
			}
			else
			{
				++corrupt_;
			}
		}
		if (it != bucket.artifacts.end())
		{
			if (it->second.source_hash == source.fingerprint && current(it->second))
			{
				++(memory ? memory_hits_ : disk_hits_);
				publish(it->second);
				lookup_us_ += elapsedUs(start);
				return it->second.dxil;
			}
			++stale_;
			bucket.artifacts.erase(it);
		}
	}
	lookup_us_ += elapsedUs(start);
	++misses_;
	Artifact artifact;
	artifact.source_hash = source.fingerprint.value();
	const auto begin = Clock::now();
	artifact.dxil = compile(artifact.includes);
	compile_us_ += elapsedUs(begin);
	compiled_bytes_ += artifact.dxil.size();
	// Preserve conflicting observations until validation, including missing-then-present includes.
	std::ranges::sort(artifact.includes, {}, &ShaderDependency::logical_name);
	const auto conflict = std::ranges::adjacent_find(artifact.includes, [](const auto& a, const auto& b)
	{
		return a.logical_name == b.logical_name && a.fingerprint != b.fingerprint;
	});
	if (conflict != artifact.includes.end())
	{
		LOG_WARNING("ShaderCache", "An include changed while compiling. Discarding unstable DXIL.");
		return {};
	}
	publish(artifact);
	if (bypass_ || artifact.dxil.empty())
	{
		return std::move(artifact.dxil);
	}
	const auto store = Clock::now();
	const auto duplicates = std::ranges::unique(artifact.includes, {}, &ShaderDependency::logical_name);
	artifact.includes.erase(duplicates.begin(), duplicates.end());
	if (!path.empty() && !write(path, key, artifact))
	{
		++write_failures_;
	}
	const auto& result = bucket.artifacts.emplace(std::move(key), std::move(artifact)).first->second;
	write_us_ += elapsedUs(store);
	return result.dxil;
}

}  // namespace render
