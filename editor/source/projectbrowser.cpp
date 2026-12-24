#include "projectbrowser.h"

#include "editorworkspace.h"
#include "projectgenerator.h"
#include "win32handle.hpp"
#include "../../samples/borealshowcase/source/ui/loadingscreen.h"
#include "../../samples/borealterrain/source/terrainplay.h"

#include <engine/core/utility/utility.h>
#include <engine/engine.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cwchar>
#include <new>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>
#include <dwmapi.h>
#include <commdlg.h>
#include <shlobj.h>


#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdi32.lib")


namespace editor
{
namespace fs = std::filesystem;

namespace
{

constexpr char kProjectHeader[] = "BorealProject 1";
constexpr std::wstring_view kOpenProjectHelper = L"--open-project-dialog ";
constexpr size_t kProjectPathCapacity = 32768;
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


bool isSameProject(const fs::path& first, const fs::path& second)
{
	std::error_code error;
	return first == second || fs::equivalent(first, second, error);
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
		if (project.is_absolute() && fs::is_regular_file(project, error) &&
			std::none_of(projects.begin(), projects.end(), [&project](const fs::path& existing) { return isSameProject(existing, project); }))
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

	std::erase_if(projects, [&project](const fs::path& existing) { return isSameProject(existing, project); });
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
	std::wstring filename(kProjectPathCapacity, L'\0');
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
		if (CommDlgExtendedError() != 0)
		{
			showProjectError(L"The Windows project file dialog failed.");
		}
		return {};
	}

	return fs::path(filename.c_str());
}


int runOpenProjectHelper(std::wstring_view handle_arg)
{
	const std::wstring argument(handle_arg);
	wchar_t* end = nullptr;
	const unsigned long long value = std::wcstoull(argument.c_str(), &end, 10);
	if (value == 0 || end == argument.c_str() || *end != L'\0')
	{
		return EXIT_FAILURE;
	}

	const HANDLE pipe = reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(value));
	const std::wstring path = browseProjectFile(false).wstring();
	if (path.empty())
	{
		return EXIT_SUCCESS;
	}
	const DWORD size = static_cast<DWORD>(path.size() * sizeof(wchar_t));
	DWORD written = 0;
	return WriteFile(pipe, path.data(), size, &written, nullptr) && written == size ? EXIT_SUCCESS : EXIT_FAILURE;
}


fs::path openProjectFile(const fs::path& editor_directory)
{
	SECURITY_ATTRIBUTES security = { sizeof(security), nullptr, TRUE };
	HANDLE reader = nullptr;
	HANDLE writer = nullptr;
	if (!CreatePipe(&reader, &writer, &security, 0))
	{
		showProjectError(L"Could not prepare the project file dialog.");
		return {};
	}
	Win32Handle read_pipe = adoptWin32Handle(reader);
	Win32Handle write_pipe = adoptWin32Handle(writer);

	// Run the shell dialog in its own process so its first-chance exceptions stay outside the editor debugger.
	SIZE_T attribute_size = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
	std::unique_ptr<std::byte[]> attributes(new (std::nothrow) std::byte[attribute_size]);
	STARTUPINFOEXW startup = {};
	startup.StartupInfo.cb = sizeof(startup);
	startup.lpAttributeList = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(attributes.get());
	PROCESS_INFORMATION child = {};
	BOOL launched = FALSE;
	if (attributes && InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attribute_size))
	{
		if (UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &writer, sizeof(writer), nullptr, nullptr))
		{
			const std::wstring executable = (editor_directory / L"Editor.exe").wstring();
			std::wstring command = L"\"" + executable + L"\" " + std::wstring(kOpenProjectHelper) +
				std::to_wstring(reinterpret_cast<UINT_PTR>(writer));
			launched = CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT,
				nullptr, nullptr, &startup.StartupInfo, &child);
		}
		DeleteProcThreadAttributeList(startup.lpAttributeList);
	}
	// Keep only the child writer open so the reader can detect EOF.
	write_pipe.reset();
	if (!launched)
	{
		showProjectError(L"Could not start the project file dialog.");
		return {};
	}
	const Win32Handle child_process = adoptWin32Handle(child.hProcess);
	const Win32Handle child_thread = adoptWin32Handle(child.hThread);

	std::wstring path(kProjectPathCapacity, L'\0');
	DWORD total_read = 0;
	const DWORD capacity = static_cast<DWORD>(path.size() * sizeof(wchar_t));
	bool read_failed = false;
	while (total_read < capacity)
	{
		DWORD bytes_read = 0;
		if (!ReadFile(read_pipe.get(), reinterpret_cast<char*>(path.data()) + total_read, capacity - total_read, &bytes_read, nullptr))
		{
			read_failed = GetLastError() != ERROR_BROKEN_PIPE;
			break;
		}
		if (bytes_read == 0)
		{
			break;
		}
		total_read += bytes_read;
	}
	read_pipe.reset();
	WaitForSingleObject(child_process.get(), INFINITE);
	DWORD exit_code = EXIT_FAILURE;
	GetExitCodeProcess(child_process.get(), &exit_code);
	if (read_failed || exit_code != EXIT_SUCCESS || total_read % sizeof(wchar_t) != 0)
	{
		showProjectError(L"Could not read the project file dialog result.");
		return {};
	}
	path.resize(total_read / sizeof(wchar_t));
	return fs::path(path);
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


struct ProjectAction
{
	int id;
	std::wstring title;
	std::wstring description;
};


struct ProjectPicker
{
	std::vector<ProjectAction> actions;
	std::vector<HWND> buttons;
	HFONT title_font = nullptr;
	HFONT action_font = nullptr;
	HFONT body_font = nullptr;
	const wchar_t* font_face = L"Segoe UI";
	UINT dpi = USER_DEFAULT_SCREEN_DPI;
	int selected = IDCANCEL;

	int scale(int value) const { return MulDiv(value, dpi, USER_DEFAULT_SCREEN_DPI); }

	void updateLayout(HWND window)
	{
		DeleteObject(title_font);
		DeleteObject(action_font);
		DeleteObject(body_font);
		title_font = CreateFontW(-scale(32), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, 0, 0, font_face);
		action_font = CreateFontW(-scale(18), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, 0, 0, font_face);
		body_font = CreateFontW(-scale(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, 0, 0, font_face);

		int action_y = 164;
		int recent_y = 164;
		for (size_t index = 0; index < actions.size(); ++index)
		{
			const bool recent = actions[index].id >= kFirstRecent;
			int& y = recent ? recent_y : action_y;
			MoveWindow(buttons[index], scale(recent ? 376 : 32), scale(y), scale(recent ? 352 : 310), scale(52), TRUE);
			y += 62;
		}
		InvalidateRect(window, nullptr, FALSE);
	}
};


constexpr COLORREF kPickerBackground = RGB(19, 23, 28);
constexpr COLORREF kPickerPanel = RGB(27, 31, 37);
constexpr COLORREF kPickerBorder = RGB(51, 61, 74);
constexpr COLORREF kPickerText = RGB(224, 232, 242);
constexpr COLORREF kPickerMuted = RGB(148, 163, 181);
constexpr COLORREF kPickerAccent = RGB(89, 184, 207);


void fillPickerRect(HDC dc, const RECT& rect, COLORREF color)
{
	const HBRUSH brush = CreateSolidBrush(color);
	FillRect(dc, &rect, brush);
	DeleteObject(brush);
}


void drawPickerText(HDC dc, HFONT font, COLORREF color, const wchar_t* text, RECT rect, UINT format = DT_END_ELLIPSIS)
{
	const HGDIOBJ previous = SelectObject(dc, font);
	SetTextColor(dc, color);
	SetBkMode(dc, TRANSPARENT);
	DrawTextW(dc, text, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | format);
	SelectObject(dc, previous);
}


LRESULT CALLBACK projectPickerProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
	if (message == WM_NCCREATE)
	{
		const CREATESTRUCTW& create = *reinterpret_cast<const CREATESTRUCTW*>(lparam);
		SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create.lpCreateParams));
	}
	ProjectPicker* picker = reinterpret_cast<ProjectPicker*>(GetWindowLongPtrW(window, GWLP_USERDATA));
	if (!picker)
	{
		return DefWindowProcW(window, message, wparam, lparam);
	}

	switch (message)
	{
	case WM_ERASEBKGND:
		return 1;
	case WM_DPICHANGED:
	{
		picker->dpi = LOWORD(wparam);
		const RECT& rect = *reinterpret_cast<const RECT*>(lparam);
		SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, SWP_NOACTIVATE | SWP_NOZORDER);
		picker->updateLayout(window);
		return 0;
	}
	case WM_PAINT:
	{
		PAINTSTRUCT paint = {};
		const HDC dc = BeginPaint(window, &paint);
		const auto scale = [picker](int value) { return picker->scale(value); };
		RECT client = {};
		GetClientRect(window, &client);
		fillPickerRect(dc, client, kPickerBackground);
		fillPickerRect(dc, { 0, 0, client.right, scale(3) }, kPickerAccent);
		fillPickerRect(dc, { scale(32), scale(113), scale(728), scale(114) }, kPickerBorder);
		fillPickerRect(dc, { scale(358), scale(133), scale(359), client.bottom - scale(24) }, kPickerBorder);
		drawPickerText(dc, picker->title_font, kPickerText, L"Boreal Editor", { scale(32), scale(26), scale(728), scale(70) });
		drawPickerText(dc, picker->body_font, kPickerMuted, L"Select a project to open in the editor.",
			{ scale(32), scale(76), scale(728), scale(100) });
		drawPickerText(dc, picker->action_font, kPickerText, L"Projects", { scale(32), scale(129), scale(342), scale(154) });
		drawPickerText(dc, picker->action_font, kPickerText, L"Recent Projects", { scale(376), scale(129), scale(728), scale(154) });
		if (picker->actions.back().id < kFirstRecent)
		{
			drawPickerText(dc, picker->body_font, kPickerMuted, L"No recent projects.", { scale(376), scale(164), scale(728), scale(192) });
		}
		EndPaint(window, &paint);
		return 0;
	}
	case WM_DRAWITEM:
	{
		const DRAWITEMSTRUCT& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
		const auto action = std::find_if(picker->actions.begin(), picker->actions.end(), [&item](const ProjectAction& candidate)
		{
			return static_cast<UINT>(candidate.id) == item.CtlID;
		});
		if (action == picker->actions.end())
		{
			return FALSE;
		}
		const bool focused = (item.itemState & ODS_FOCUS) != 0;
		const bool pressed = (item.itemState & ODS_SELECTED) != 0;
		const bool primary = action->id == kOpenProject;
		fillPickerRect(item.hDC, item.rcItem, focused ? kPickerAccent : kPickerBorder);
		RECT surface = item.rcItem;
		InflateRect(&surface, -1, -1);
		const COLORREF background = pressed ? RGB(48, 112, 143) : primary ? RGB(38, 76, 93) : focused ? RGB(39, 51, 63) : kPickerPanel;
		fillPickerRect(item.hDC, surface, background);
		const int inset = picker->scale(12);
		const RECT title = { surface.left + inset, surface.top + picker->scale(4), surface.right - inset, surface.top + picker->scale(27) };
		const RECT desc = { title.left, title.bottom, title.right, surface.bottom - picker->scale(3) };
		drawPickerText(item.hDC, picker->action_font, kPickerText, action->title.c_str(), title);
		drawPickerText(item.hDC, picker->body_font, kPickerMuted, action->description.c_str(), desc,
			action->id >= kFirstRecent ? DT_PATH_ELLIPSIS : DT_END_ELLIPSIS);
		return TRUE;
	}
	case WM_COMMAND:
		if (lparam != 0 && HIWORD(wparam) == BN_CLICKED)
		{
			picker->selected = LOWORD(wparam);
			DestroyWindow(window);
			return 0;
		}
		break;
	case WM_CLOSE:
		DestroyWindow(window);
		return 0;
	}
	return DefWindowProcW(window, message, wparam, lparam);
}


int showProjectPicker(const fs::path& showcase, const std::vector<fs::path>& recent, const fs::path& editor_directory)
{
	ProjectPicker picker;
	picker.actions = {
		{ kOpenProject, L"Open Project", L"Browse for a .borealproject file." },
		{ kNewProject, L"New Project", L"Create a Visual Studio project." }
	};
	if (!showcase.empty())
	{
		picker.actions.push_back({ kSampleProject, L"Boreal Showcase", L"Open the rendering test scenes." });
	}
	for (size_t index = 0; index < recent.size(); ++index)
	{
		picker.actions.push_back({ kFirstRecent + static_cast<int>(index), recent[index].stem().wstring(), recent[index].parent_path().make_preferred().wstring() });
	}

	const HINSTANCE instance = GetModuleHandleW(nullptr);
	const wchar_t* class_name = L"BorealProjectPicker";
	WNDCLASSEXW window_class = { sizeof(WNDCLASSEXW) };
	window_class.lpfnWndProc = projectPickerProcedure;
	window_class.hInstance = instance;
	window_class.hIcon = LoadIconW(instance, L"BOREAL_APPLICATION_ICON");
	window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	window_class.lpszClassName = class_name;
	if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
	{
		showProjectError(L"Could not open the project browser.");
		return IDCANCEL;
	}

	MONITORINFO monitor = { sizeof(monitor) };
	POINT cursor = {};
	GetCursorPos(&cursor);
	GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitor);
	constexpr DWORD kStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
	constexpr DWORD kExtendedStyle = WS_EX_CONTROLPARENT;
	const HWND window = CreateWindowExW(kExtendedStyle, class_name, L"Boreal Editor", kStyle,
		monitor.rcWork.left, monitor.rcWork.top, 0, 0, nullptr, nullptr, instance, &picker);
	if (!window)
	{
		showProjectError(L"Could not open the project browser.");
		return IDCANCEL;
	}

	picker.dpi = GetDpiForWindow(window);
	const BOOL dark_title = TRUE;
	constexpr DWORD kUseImmersiveDarkMode = 20;
	DwmSetWindowAttribute(window, kUseImmersiveDarkMode, &dark_title, sizeof(dark_title));
	const fs::path font_path = editor_directory / L"fonts/SourceSans3-Regular.ttf";
	const bool has_private_font = AddFontResourceExW(font_path.c_str(), FR_PRIVATE, nullptr) != 0;
	if (has_private_font)
	{
		picker.font_face = L"Source Sans 3";
	}
	for (const ProjectAction& action : picker.actions)
	{
		picker.buttons.push_back(CreateWindowExW(0, L"BUTTON", action.title.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(action.id)), instance, nullptr));
	}
	picker.updateLayout(window);

	const size_t project_actions = showcase.empty() ? 2 : 3;
	const int rows = static_cast<int>(std::max(project_actions, recent.size()));
	RECT bounds = { 0, 0, picker.scale(760), picker.scale(188 + rows * 62) };
	AdjustWindowRectExForDpi(&bounds, kStyle, FALSE, kExtendedStyle, picker.dpi);
	const int width = bounds.right - bounds.left;
	const int height = bounds.bottom - bounds.top;
	const int x = monitor.rcWork.left + (monitor.rcWork.right - monitor.rcWork.left - width) / 2;
	const int y = monitor.rcWork.top + (monitor.rcWork.bottom - monitor.rcWork.top - height) / 2;
	SetWindowPos(window, nullptr, x, y, width, height, SWP_NOZORDER | SWP_SHOWWINDOW);
	SetFocus(picker.buttons.front());

	MSG message = {};
	BOOL result = TRUE;
	while (IsWindow(window) && (result = GetMessageW(&message, nullptr, 0, 0)) > 0)
	{
		if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE)
		{
			DestroyWindow(window);
		}
		else if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN && GetParent(GetFocus()) == window)
		{
			SendMessageW(GetFocus(), BM_CLICK, 0, 0);
		}
		else if (!IsDialogMessageW(window, &message))
		{
			TranslateMessage(&message);
			DispatchMessageW(&message);
		}
	}
	if (IsWindow(window))
	{
		DestroyWindow(window);
	}
	if (result == 0)
	{
		PostQuitMessage(static_cast<int>(message.wParam));
	}
	DeleteObject(picker.title_font);
	DeleteObject(picker.action_font);
	DeleteObject(picker.body_font);
	if (has_private_font)
	{
		RemoveFontResourceExW(font_path.c_str(), FR_PRIVATE, nullptr);
	}
	return picker.selected;
}


fs::path selectProject(const fs::path& showcase, const std::vector<fs::path>& recent, const fs::path& editor_directory)
{
	while (true)
	{
		const int selected = showProjectPicker(showcase, recent, editor_directory);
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
		const fs::path project = selected == kNewProject ? createProject(editor_directory) : openProjectFile(editor_directory);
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


int runProjectBrowser(std::wstring_view command_line)
{
	if (command_line.starts_with(kOpenProjectHelper))
	{
		return runOpenProjectHelper(command_line.substr(kOpenProjectHelper.size()));
	}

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

		EditorWorkspace workspace(settings, project);
		std::unique_ptr<Engine> engine = Engine::create(utility::translateWStringToString(settings.wstring()), workspace);
		if (!engine)
		{
			showProjectError(L"Could not start the engine for this project.");
			continue;
		}

		saveRecentProject(recent_list, recent, project);
		std::unique_ptr<showcase::LoadingScreen> loading_screen;
		if (!showcase.empty() && fs::equivalent(project, showcase, error))
		{
			loading_screen = showcase::LoadingScreen::create(engine->getRenderDevice(), project.parent_path() / L"data/ui");
		}
		if (loading_screen)
		{
			engine->run(workspace, [&loading_screen](Engine& game, double) { loading_screen->update(game); },
				[&loading_screen](const Engine& game, render::ITexture& target, render::EResourceState target_state)
			{
				loading_screen->draw(game.getLastSceneChangeResult(), target, target_state);
			});
		}
		else
		{
			engine->run(workspace, borealterrain::updateTerrainPlay);
		}
		return EXIT_SUCCESS;
	}
}

} // namespace editor
