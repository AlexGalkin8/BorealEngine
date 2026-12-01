#include "projectbrowser.h"

#include "editorworkspace.h"
#include "projectgenerator.h"

#include <engine/core/utility/utility.h>
#include <engine/engine.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>


#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' " \
	"version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")


namespace editor
{
namespace fs = std::filesystem;

namespace
{

constexpr char kProjectHeader[] = "BorealProject 1";
constexpr int kOpenProject = 100;
constexpr int kNewProject = 101;
constexpr int kSampleProject = 102;
constexpr int kFirstRecent = 200;
constexpr size_t kMaxRecentProjects = 5;


void showProjectError(const wchar_t* message)
{
	MessageBoxW(nullptr, message, L"Boreal Editor", MB_OK | MB_ICONERROR);
}


fs::path findShowcase(fs::path directory)
{
	while (!directory.empty())
	{
		const fs::path project = directory / L"samples/borealshowcase/BorealShowcase.borealproject";
		std::error_code error;
		if (fs::is_regular_file(project, error))
		{
			return project;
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


fs::path getRecentListPath()
{
	PWSTR local_app_data = nullptr;
	if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)))
	{
		return {};
	}

	const fs::path path = fs::path(local_app_data) / L"BorealEditor/recent-projects.txt";
	CoTaskMemFree(local_app_data);
	return path;
}


std::vector<fs::path> loadRecentProjects(const fs::path& list_path)
{
	std::vector<fs::path> projects;
	if (list_path.empty())
	{
		return projects;
	}

	std::ifstream stream(list_path);
	std::string line;
	while (projects.size() < kMaxRecentProjects && std::getline(stream, line))
	{
		const fs::path project(utility::translateStringToWString(line));
		std::error_code error;
		if (project.is_absolute() && fs::is_regular_file(project, error))
		{
			projects.push_back(project);
		}
	}

	return projects;
}


void saveRecentProject(const fs::path& list_path, std::vector<fs::path>& projects, const fs::path& project)
{
	if (list_path.empty())
	{
		return;
	}

	std::erase(projects, project);
	projects.insert(projects.begin(), project);
	if (projects.size() > kMaxRecentProjects)
	{
		projects.resize(kMaxRecentProjects);
	}

	std::error_code error;
	fs::create_directories(list_path.parent_path(), error);
	if (error)
	{
		return;
	}

	std::ofstream stream(list_path);
	for (const fs::path& recent : projects)
	{
		stream << utility::translateWStringToString(recent.wstring()) << '\n';
	}
}


fs::path browseProjectFile(bool create_project)
{
	std::wstring filename(32768, L'\0');
	OPENFILENAMEW options = {};
	options.lStructSize = sizeof(options);
	options.lpstrFilter = L"Boreal projects (*.borealproject)\0*.borealproject\0";
	options.lpstrFile = filename.data();
	options.nMaxFile = static_cast<DWORD>(filename.size());
	options.lpstrDefExt = L"borealproject";
	options.lpstrTitle = create_project ? L"Choose a name for the new project folder" : L"Open Boreal project";
	options.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
	if (!create_project)
	{
		options.Flags |= OFN_FILEMUSTEXIST;
	}
	const BOOL chosen = create_project ? GetSaveFileNameW(&options) : GetOpenFileNameW(&options);
	if (!chosen)
	{
		return {};
	}

	return fs::path(filename.c_str());
}


fs::path createProject(const fs::path& editor_directory)
{
	const fs::path selection = browseProjectFile(true);
	if (selection.empty())
	{
		return {};
	}

	const fs::path name = selection.stem();
	const fs::path project = selection.parent_path() / name / (name.wstring() + L".borealproject");
	const std::wstring_view error = generateProject(project, editor_directory);
	if (!error.empty())
	{
		showProjectError(std::wstring(error).c_str());
		return {};
	}

	return project;
}


fs::path selectProject(const fs::path& showcase, const std::vector<fs::path>& recent, const fs::path& editor_directory)
{
	std::vector<std::wstring> recent_labels;
	for (const fs::path& path : recent)
	{
		recent_labels.push_back(L"Recent: " + path.stem().wstring() + L"\n" + path.parent_path().wstring());
	}

	std::vector<TASKDIALOG_BUTTON> buttons = {
		{ kOpenProject, L"Open Project\nBrowse for an existing Boreal project." },
		{ kNewProject, L"New Project\nCreate an empty scene and a Visual Studio solution." }
	};
	if (!showcase.empty())
	{
		buttons.push_back({ kSampleProject, L"Sample: Boreal Showcase\nOpen the rendering test scenes." });
	}

	for (size_t index = 0; index < recent_labels.size(); ++index)
	{
		buttons.push_back({ kFirstRecent + static_cast<int>(index), recent_labels[index].c_str() });
	}

	TASKDIALOGCONFIG dialog = {};
	dialog.cbSize = sizeof(dialog);
	dialog.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
	dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
	dialog.pszWindowTitle = L"Boreal Editor";
	dialog.pszMainInstruction = L"Open or create a project";
	dialog.cButtons = static_cast<UINT>(buttons.size());
	dialog.pButtons = buttons.data();
	dialog.nDefaultButton = kOpenProject;

	while (true)
	{
		int selected = IDCANCEL;
		if (FAILED(TaskDialogIndirect(&dialog, &selected, nullptr, nullptr)))
		{
			showProjectError(L"Could not open the project browser.");
			return {};
		}

		if (selected == IDCANCEL)
		{
			return {};
		}

		if (selected == kSampleProject)
		{
			return showcase;
		}

		if (selected >= kFirstRecent && static_cast<size_t>(selected - kFirstRecent) < recent.size())
		{
			return recent[static_cast<size_t>(selected - kFirstRecent)];
		}

		const fs::path project = selected == kNewProject ? createProject(editor_directory) : browseProjectFile(false);
		if (!project.empty())
		{
			return project;
		}
	}
}


fs::path readProjectSettings(const fs::path& project)
{
	std::ifstream descriptor(project);
	std::string header;
	std::string settings;
	if (!std::getline(descriptor, header) || header != kProjectHeader || !std::getline(descriptor, settings) || settings.empty())
	{
		return {};
	}

	const fs::path relative_path(utility::translateStringToWString(settings));
	if (relative_path.has_root_path())
	{
		return {};
	}

	const fs::path path = project.parent_path() / relative_path;
	std::error_code error;
	return fs::is_regular_file(path, error) ? path : fs::path{};
}

} // namespace


int runProjectBrowser()
{
	const fs::path executable_dir(utility::getExecutableDirectory());
	if (executable_dir.empty())
	{
		showProjectError(L"Could not locate the editor executable.");
		return EXIT_FAILURE;
	}

	const fs::path showcase = findShowcase(executable_dir);
	const fs::path recent_list = getRecentListPath();
	std::vector<fs::path> recent = loadRecentProjects(recent_list);
	while (true)
	{
		const fs::path project = selectProject(showcase, recent, executable_dir);
		if (project.empty())
		{
			return EXIT_SUCCESS;
		}

		const fs::path settings = readProjectSettings(project);
		if (settings.empty())
		{
			showProjectError(L"The project descriptor is invalid or its settings file is missing.");
			continue;
		}

		std::error_code error;
		fs::current_path(project.parent_path(), error);
		if (error)
		{
			showProjectError(L"Could not open the project folder.");
			continue;
		}

		EditorWorkspace workspace(settings);
		std::unique_ptr<Engine> engine = Engine::create(utility::translateWStringToString(settings.wstring()), workspace);
		if (!engine)
		{
			showProjectError(L"Could not start the engine for this project.");
			continue;
		}

		saveRecentProject(recent_list, recent, project);
		engine->run(workspace);
		return EXIT_SUCCESS;
	}
}

} // namespace editor
