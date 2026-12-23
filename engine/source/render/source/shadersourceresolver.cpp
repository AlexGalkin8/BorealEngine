#include "shadersourceresolver.hpp"

#include <algorithm>
#include <cwctype>
#include <format>
#include <fstream>
#include <utility>


namespace render {

namespace {

namespace fs = std::filesystem;

std::string utf8(const fs::path& path)
{
	const auto bytes = path.generic_u8string();
	return { bytes.begin(), bytes.end() };
}

bool readSource(const fs::path& path, std::string& source)
{
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	const std::streamoff size = file.tellg();
	if (size < 0)
	{
		return false;
	}
	source.resize(static_cast<size_t>(size));
	file.seekg(0);
	return static_cast<bool>(file.read(source.data(), size));
}

// Stable across processes. Only the contents, never the checkout path, contribute to the fingerprint.
uint64_t hashSource(std::string_view source)
{
	uint64_t hash = 14695981039346656037ull;
	for (unsigned char byte : source)
	{
		hash = (hash ^ byte) * 1099511628211ull;
	}
	return hash;
}

#ifndef BOREAL_DEPLOY
fs::path snapshotKey(const fs::path& path)
{
#ifdef _WIN32
	auto name = path.native();
	std::ranges::transform(name, name.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
	return name;
#else
	return path;
#endif
}
#endif


fs::path normalizeRoot(const fs::path& root)
{
	if (root.empty())
	{
		return {};
	}
	std::error_code error;
	const auto absolute = fs::absolute(root, error);
	if (error)
	{
		return {};
	}
	const auto path = fs::weakly_canonical(absolute, error);
	if (error)
	{
		return {};
	}
	return path.has_filename() ? path : path.parent_path();
}

}  // namespace


ShaderSourceRoots ShaderSourceRoots::discover(const fs::path& executable_directory, const fs::path& project_directory)
{
	ShaderSourceRoots roots{ executable_directory / L"shaders", project_directory, executable_directory / L"shader-includes" };
#ifndef BOREAL_DEPLOY
	std::error_code error;
	if (!fs::is_directory(roots.engine, error))
	{
		for (auto parent = executable_directory; !parent.empty(); parent = parent.parent_path())
		{
			const auto candidate = parent / L"engine/shaders";
			if (fs::is_directory(candidate, error))
			{
				roots.engine = candidate;
				break;
			}
			if (parent == parent.root_path())
			{
				break;
			}
		}
	}
#endif
	return roots;
}


ShaderSourceResolver::ShaderSourceResolver(ShaderSourceRoots roots)
	: roots_{ normalizeRoot(roots.engine), normalizeRoot(roots.project), normalizeRoot(roots.vendor) }
{
#ifndef BOREAL_DEPLOY
	if (roots_.engine.empty())
	{
		return;
	}
	// Lazy pipelines use the same CPU contracts as the pipelines compiled at startup.
	std::error_code error;
	fs::recursive_directory_iterator it(roots_.engine / L"shared", error);
	for (; !error && it != fs::recursive_directory_iterator{}; it.increment(error))
	{
		const auto& path = it->path();
		std::string source;
		if (snapshotKey(path.extension()) == L".hlsli" && readSource(path, source))
		{
			shared_headers_.emplace(snapshotKey(path), std::move(source));
		}
	}
#endif
}


fs::path ShaderSourceResolver::changedSharedHeader() const
{
#ifndef BOREAL_DEPLOY
	if (roots_.engine.empty())
	{
		return {};
	}
	std::error_code error;
	const auto shared = roots_.engine / "shared";
	if (fs::exists(shared, error))
	{
		for (fs::recursive_directory_iterator it(shared, error); !error && it != fs::recursive_directory_iterator{}; it.increment(error))
		{
			const auto key = snapshotKey(it->path());
			if (key.extension() == L".hlsli" && !shared_headers_.contains(key))
			{
				return it->path();
			}
		}
	}
	if (error)
	{
		return shared;
	}
#endif
	std::string source;
	for (const auto& [path, original] : shared_headers_)
	{
		if (!readSource(path, source) || source != original)
		{
			return path;
		}
	}
	return {};
}


std::optional<uint64_t> ShaderSourceResolver::fingerprint(const fs::path& path)
{
	std::string source;
	if (!readSource(path, source))
	{
		return std::nullopt;
	}
	return hashSource(source);
}


bool ShaderSourceResolver::resolveEntry(std::wstring_view name, ShaderDependency& file, std::string& error) const
{
	std::string unused;
	return load(name, true, file, unused, error, true);
}


bool ShaderSourceResolver::loadEntry(std::wstring_view name, ShaderDependency& file, std::string& source, std::string& error) const
{
	return load(name, true, file, source, error);
}


bool ShaderSourceResolver::loadInclude(std::wstring_view candidate, ShaderDependency& file, std::string& source, std::string& error) const
{
	return load(candidate, false, file, source, error);
}


bool ShaderSourceResolver::load(std::wstring_view name, bool entry, ShaderDependency& file, std::string& source, std::string& error, bool name_only) const
{
	source.clear();
	file = {};
	error.clear();
	std::wstring input(name);
	std::ranges::replace(input, L'\\', L'/');
	std::wstring_view relative(input);
	if (relative.starts_with(L"./"))
	{
		relative.remove_prefix(2);
	}
	// DXC can prefix a candidate with the literal -I argument (e.g. engine:./common/math.hlsli).
	const auto colon = relative.find(L':');
	std::wstring_view prefix = L"engine";
	if (colon != relative.npos)
	{
		prefix = relative.substr(0, colon);
		relative.remove_prefix(colon + 1);
		if (relative.starts_with(L"/"))
		{
			relative.remove_prefix(1);
		}
		else if (!entry && relative.starts_with(L"./"))
		{
			relative.remove_prefix(2);
		}
		else
		{
			error = std::format("Invalid shader path '{}'.", utf8(input));
			return false;
		}
	}

	const fs::path* root = nullptr;
	if (prefix == L"engine")
	{
		root = &roots_.engine;
	}
	if (prefix == L"project")
	{
		root = &roots_.project;
	}
	if (prefix == L"vendor")
	{
		root = &roots_.vendor;
	}
	if (!root || root->empty())
	{
		error = std::format("Unknown or unconfigured shader root in '{}'.", utf8(input));
		return false;
	}

	auto local = fs::path(relative).lexically_normal();
	if (relative.empty() || relative.front() == L'/' || relative.find(L':') != relative.npos ||
		!local.has_filename() || local == L"." || *local.begin() == L"..")
	{
		error = std::format("Invalid shader path or root escape '{}'.", utf8(input));
		return false;
	}
	if (entry && !local.has_extension())
	{
		local += L".hlsl";
	}
	file.logical_name = std::wstring(prefix) + L":/" + local.generic_wstring();
	if (name_only)
	{
		return true;
	}
	const auto path = *root / local;
	std::error_code ec;
	const auto resolved = fs::weakly_canonical(path, ec);
	if (ec || std::mismatch(root->begin(), root->end(), resolved.begin(), resolved.end()).first != root->end())
	{
		error = std::format("Cannot resolve '{}' inside '{}': '{}'.", utf8(file.logical_name), utf8(*root), utf8(path));
		return false;
	}
	file.path = path;
#ifndef BOREAL_DEPLOY
	if (root == &roots_.engine && snapshotKey(*local.begin()) == L"shared" && snapshotKey(local.extension()) == L".hlsli")
	{
		const auto it = shared_headers_.find(snapshotKey(path));
		if (it == shared_headers_.end())
		{
			error = std::format("Shared header '{}' absent at startup. Rebuild and restart.", utf8(path));
			return false;
		}
		source = it->second;
		file.fingerprint = hashSource(source);
		return true;
	}
#endif
	if (!readSource(path, source))
	{
		error = std::format("Could not read '{}' at '{}'.", utf8(file.logical_name), utf8(path));
		return false;
	}
	file.fingerprint = hashSource(source);
	return true;
}

}  // namespace render
