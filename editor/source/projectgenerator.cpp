#include "projectgenerator.h"
#include "projectdescriptor.h"
#include "levelstorage.h"

#include <engine/core/utility/utility.h>

#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include <windows.h>
#include <objbase.h>


namespace editor
{
namespace fs = std::filesystem;

namespace
{

fs::path findEngineDirectory(fs::path directory)
{
	while (!directory.empty())
	{
		const fs::path engine_directory = directory / L"engine";
		std::error_code error;
		if (fs::is_regular_file(engine_directory / L"BorealEngine.slnx", error))
		{
			return engine_directory;
		}

		const fs::path parent = directory.parent_path();
		if (parent == directory)
		{
			break;
		}
		directory = parent;
	}

	return {};
}


std::wstring makeProjectGuid()
{
	GUID guid;
	wchar_t text[39] = {};
	if (FAILED(CoCreateGuid(&guid)) || StringFromGUID2(guid, text, 39) != 39)
	{
		return {};
	}

	return std::wstring(text + 1, 36);
}


std::string escapeXml(std::string_view value)
{
	std::string escaped;
	for (const char character : value)
	{
		switch (character)
		{
		case '&': escaped += "&amp;"; break;
		case '<': escaped += "&lt;"; break;
		case '>': escaped += "&gt;"; break;
		case '"': escaped += "&quot;"; break;
		case '\'': escaped += "&apos;"; break;
		default: escaped += character; break;
		}
	}
	return escaped;
}


struct TemplateValues
{
	std::string engine_path;
	std::string project_name;
	std::string project_guid;
};


bool writeTemplate(const fs::path& source, const fs::path& destination, const TemplateValues& values)
{
	std::ifstream input(source, std::ios::binary);
	if (!input)
	{
		return false;
	}

	std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
	if (text.empty() || input.bad())
	{
		return false;
	}

	const auto replace_token = [&text](std::string_view token, std::string_view value)
	{
		size_t position = 0;
		while ((position = text.find(token, position)) != std::string::npos)
		{
			text.replace(position, token.size(), value);
			position += value.size();
		}
	};
	replace_token("@ENGINE_PATH@", values.engine_path);
	replace_token("@PROJECT_NAME@", values.project_name);
	replace_token("@PROJECT_GUID@", values.project_guid);

	std::ofstream output(destination, std::ios::binary);
	output.write(text.data(), static_cast<std::streamsize>(text.size()));
	output.close();
	return output.good();
}


bool writeProjectFiles(const fs::path& staging, const fs::path& templates, const fs::path& name, const TemplateValues& values)
{
	if (!writeTemplate(templates / L"gitignore.in", staging / L".gitignore", values))
	{
		return false;
	}
	// The standalone Editor can create and play levels without an engine checkout.
	if (values.engine_path.empty())
	{
		return true;
	}

	std::error_code error;
	if (!fs::create_directory(staging / L"source", error))
	{
		return false;
	}

	return writeTemplate(templates / L"game.slnx.in", staging / (name.wstring() + L".slnx"), values) &&
		writeTemplate(templates / L"game.vcxproj.in", staging / (name.wstring() + L".vcxproj"), values) &&
		writeTemplate(templates / L"NuGet.Config.in", staging / L"NuGet.Config", values) &&
		writeTemplate(templates / L"main.cpp.in", staging / L"source/main.cpp", values);
}

} // namespace


bool canGenerateSolution(const fs::path& editor_directory)
{
	return !findEngineDirectory(editor_directory).empty();
}


std::wstring_view generateProject(const fs::path& project, const fs::path& editor_directory)
{
	const fs::path engine_directory = findEngineDirectory(editor_directory);
	const std::wstring guid = makeProjectGuid();
	const fs::path directory = project.parent_path();
	const std::wstring project_name = project.stem().wstring();
	if (guid.empty())
	{
		return L"Could not allocate a new project ID.";
	}
	if (project_name.empty() || project_name.find_first_of(L"$%;@") != std::wstring::npos)
	{
		return L"Choose a project name without $, %, ;, or @ characters.";
	}

	const fs::path relative_engine = engine_directory.empty() ? fs::path{} : engine_directory.lexically_relative(directory);
	const fs::path engine_path = relative_engine.empty() ? engine_directory : relative_engine;
	const TemplateValues values = {
		escapeXml(utility::translateWStringToString(engine_path.generic_wstring())),
		escapeXml(utility::translateWStringToString(project_name)),
		utility::translateWStringToString(guid)
	};

	std::error_code error;
	if (fs::exists(directory, error) || error)
	{
		return L"The destination exists or could not be accessed. Choose an unused folder.";
	}

	const fs::path staging = directory.parent_path() / (L".boreal-" + guid);
	if (!fs::create_directory(staging, error))
	{
		return L"Could not create a temporary folder beside the destination.";
	}

	std::wstring_view failure = L"Could not copy the startup scene and settings.";
	// Do not inherit old levels, sidecars or caches from an incremental Editor build.
	const auto data = staging / L"data";
	fs::create_directory(data, error);
	const auto config = staging / L"config";
	if (!error) fs::create_directory(config, error);
	for (const auto* file : { L"settings.json", L"input.json" })
	{
		if (error) break;
		fs::copy_file(editor_directory / L"config" / file, config / file, error);
	}
	if (!error && !createLevelFile(data / L"scenes/empty.bscene", "empty"))
	{
		error = std::make_error_code(std::errc::io_error);
	}
	if (!error)
	{
		failure = L"Could not write the project files. Check the templates folder beside Editor.exe.";
	}
	if (!error && writeProjectFiles(staging, editor_directory / L"templates", project.stem(), values))
	{
		failure = L"Could not write the project descriptor.";
		if (writeNewProjectDescriptor(staging / project.filename()))
		{
			failure = L"Could not move the completed project to its final location.";
			fs::rename(staging, directory, error);
			if (!error)
			{
				return {};
			}
		}
	}

	fs::remove_all(staging, error);
	return failure;
}

} // namespace editor
