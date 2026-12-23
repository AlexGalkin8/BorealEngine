#pragma once

#include "shadersourceresolver.hpp"

#include <array>
#include <atomic>
#include <functional>
#include <mutex>
#include <span>
#include <unordered_map>
#include <unordered_set>


namespace render {

// DXIL is independent of the device and PSO. The cache lives as long as one DXC compiler.
class D3D12ShaderCache
{
public:
	using Bytecode = std::vector<uint8_t>;
	using Compile = std::function<Bytecode(ShaderDependencies&)>;

	D3D12ShaderCache(const ShaderSourceResolver& resolver, const std::filesystem::path& compiler,
		const std::filesystem::path& validator);
	~D3D12ShaderCache();

	Bytecode getOrCompile(const ShaderDependency& source, std::span<const wchar_t* const> arguments,
		ShaderDependencies* dependencies, const Compile& compile);

private:
	struct Artifact
	{
		uint64_t source_hash = 0;
		ShaderDependencies includes;
		Bytecode dxil;
	};

	struct Bucket
	{
		std::mutex mutex;
		std::unordered_map<std::string, Artifact> artifacts;
		std::unordered_set<uint64_t> requests;
	};

	bool current(Artifact& artifact) const;
	bool read(const std::filesystem::path& path, const std::string& key, Artifact& artifact) const;
	bool write(const std::filesystem::path& path, const std::string& key, const Artifact& artifact) const;

	const ShaderSourceResolver& resolver_;
	std::filesystem::path directory_;
	std::string toolchain_;
	bool bypass_ = false;
	// Identical requests share one compilation. Other buckets can progress independently.
	std::array<Bucket, 32> buckets_;
	std::atomic_uint64_t memory_hits_{}, disk_hits_{}, misses_{}, stale_{}, corrupt_{}, write_failures_{};
	std::atomic_uint64_t compile_us_{}, lookup_us_{}, write_us_{}, compiled_bytes_{};
};

}  // namespace render
