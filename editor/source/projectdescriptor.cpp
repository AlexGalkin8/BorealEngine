#include "projectdescriptor.h"
#include "jsonfile.hpp"

#include <engine/core/utility/buildinfo.h>
#include <engine/core/utility/utility.h>

#include <charconv>
#include <format>
#include <fstream>
#include <string_view>


namespace editor {

namespace {

constexpr std::string_view kHeader = "BorealProject ";
constexpr uint32_t kProjectFormatVersion = 1;
constexpr std::string_view kEngineTag = "engine_version ";

}  // namespace


std::wstring readProjectSettings(const std::filesystem::path& project, std::filesystem::path& settings)
{
	settings.clear();
	std::ifstream descriptor(project);
	std::string header;
	if (!std::getline(descriptor, header) || !header.starts_with(kHeader))
	{
		return L"Missing or invalid Boreal project header.";
	}

	uint32_t version = 0;
	const char* end = header.data() + header.size();
	const auto result = std::from_chars(header.data() + kHeader.size(), end, version);
	if (result.ec != std::errc{} || result.ptr != end || version == 0)
	{
		return L"Invalid Boreal project format version.";
	}
	if (version != kProjectFormatVersion)
	{
		return std::format(L"Unsupported project format {}. This editor supports format {}.", version, kProjectFormatVersion);
	}

	std::string path;
	if (!std::getline(descriptor, path) || path.empty() || path.find('\0') != std::string::npos)
	{
		return L"Missing or invalid project settings path.";
	}
	// Original format 1 descriptors end after the path. The writer version is informational.
	std::string metadata;
	if (std::getline(descriptor, metadata) && !metadata.empty() && (!metadata.starts_with(kEngineTag) || metadata.size() == kEngineTag.size()))
	{
		return L"Invalid project engine version metadata.";
	}

	const std::filesystem::path relative_path(utility::translateStringToWString(path));
	if (relative_path.has_root_path())
	{
		return L"The project settings path must be relative.";
	}
	const auto resolved = project.parent_path() / relative_path;
	std::error_code error;
	if (!std::filesystem::is_regular_file(resolved, error))
	{
		return L"Could not find the project settings file.";
	}
	settings = resolved;
	return {};
}


bool writeNewProjectDescriptor(const std::filesystem::path& project)
{
	std::error_code error;
	if (std::filesystem::exists(project, error) || error)
	{
		return false;
	}

	std::ofstream descriptor(project);
	descriptor << kHeader << kProjectFormatVersion << "\nconfig/settings.json\n" << kEngineTag << core::getEngineVersion().text << '\n';
	descriptor.close();
	return descriptor.good();
}


bool setStartupLevel(const std::filesystem::path& path, const std::string& name)
{
	auto document = jsonfile::read(path);
	if (!document.is_object() || name.empty() || name.find('\0') != std::string::npos) return false;

	const auto engine = document.find("engine");
	if (engine == document.end())
	{
		if (!document.contains("default_scene_name")) return false;
		document["default_scene_name"] = name;
	}
	else if (engine->is_object())
	{
		(*engine)["default_scene_name"] = name;
	}
	else if (engine->is_array())
	{
		for (auto& option : *engine)
		{
			if (option.is_object() && option.contains("default_scene_name"))
			{
				option["default_scene_name"] = name;
				return jsonfile::replace(path, document);
			}
		}
		engine->push_back({ { "default_scene_name", name } });
	}
	else
	{
		return false;
	}
	return jsonfile::replace(path, document);
}

}  // namespace editor
