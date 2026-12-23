#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>


namespace render {

struct ShaderSourceRoots
{
	std::filesystem::path engine;
	std::filesystem::path project;
	std::filesystem::path vendor;

	static ShaderSourceRoots discover(const std::filesystem::path& executable_directory, const std::filesystem::path& project_directory);
};

struct ShaderDependency
{
	std::wstring logical_name;
	std::filesystem::path path;
	// Missing higher-priority candidates must also participate in invalidation.
	std::optional<uint64_t> fingerprint;
};

using ShaderDependencies = std::vector<ShaderDependency>;

class ShaderSourceResolver
{
public:
	explicit ShaderSourceResolver(ShaderSourceRoots roots);

	// Unqualified entry points retain the engine root and optional .hlsl extension.
	// Resolve the virtual name without accessing a source file (embedded DXIL).
	bool resolveEntry(std::wstring_view name, ShaderDependency& file, std::string& error) const;
	bool loadEntry(std::wstring_view name, ShaderDependency& file, std::string& source, std::string& error) const;
	// The preprocessor supplies a candidate relative to the including file or an include search root.
	bool loadInclude(std::wstring_view candidate, ShaderDependency& file, std::string& source, std::string& error) const;

	static std::optional<uint64_t> fingerprint(const std::filesystem::path& path);
	std::filesystem::path changedSharedHeader() const;

private:
	bool load(std::wstring_view name, bool entry, ShaderDependency& file, std::string& source, std::string& error, bool name_only = false) const;

	ShaderSourceRoots roots_;
	std::unordered_map<std::filesystem::path, std::string> shared_headers_;
};

}  // namespace render
