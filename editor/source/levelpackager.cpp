#include "levelpackager.h"

#include <engine/core/utility/utility.h>

#include <array>
#include <fstream>

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>


namespace editor {
namespace {

std::filesystem::path findVswhere()
{
	PWSTR program_files = nullptr;
	if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFilesX86, KF_FLAG_DEFAULT, nullptr, &program_files)))
	{
		return {};
	}
	const std::filesystem::path directory(program_files);
	CoTaskMemFree(program_files);
	return directory / L"Microsoft Visual Studio" / L"Installer" / L"vswhere.exe";
}


HANDLE launchHidden(const std::filesystem::path& executable, const std::filesystem::path& working_directory,
	std::wstring_view arguments, HANDLE output = nullptr, HANDLE input = nullptr)
{
	STARTUPINFOW startup = {};
	startup.cb = sizeof(startup);
	if (output)
	{
		startup.dwFlags = STARTF_USESTDHANDLES;
		startup.hStdInput = input;
		startup.hStdOutput = output;
		startup.hStdError = output;
	}
	PROCESS_INFORMATION child = {};
	std::wstring command = L"\"" + executable.wstring() + L"\" " + std::wstring(arguments);
	if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, output != nullptr, CREATE_NO_WINDOW,
		nullptr, working_directory.c_str(), &startup, &child))
	{
		return nullptr;
	}
	CloseHandle(child.hThread);
	return child.hProcess;
}


bool openWithShell(const std::filesystem::path& path, const std::filesystem::path& working_directory)
{
	return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, working_directory.c_str(), SW_SHOWNORMAL)) > 32;
}

} // namespace


LevelPackager::LevelPackager(const std::filesystem::path& project)
	: project_directory_(project.parent_path())
{
	std::filesystem::path solution = project;
	solution.replace_extension(L".slnx");
	std::error_code error;
	if (!std::filesystem::is_regular_file(solution, error))
	{
		return;
	}

	std::filesystem::path build_project = project;
	build_project.replace_extension(L".vcxproj");
	std::ifstream input(build_project);
	std::string line;
	while (std::getline(input, line))
	{
		if (line.find("applicationdeploy.targets") != std::string::npos)
		{
			executable_name_ = project.filename().replace_extension(L".exe");
			solution_ = std::move(solution);
			break;
		}
	}
}


LevelPackager::~LevelPackager()
{
	if (process_)
	{
		CloseHandle(process_);
	}
	if (discovery_output_)
	{
		CloseHandle(discovery_output_);
	}
}


bool LevelPackager::isAvailable() const
{
	return !solution_.empty();
}


bool LevelPackager::isRunning() const
{
	return process_ != nullptr;
}


bool LevelPackager::hasPackage() const
{
	return succeeded_;
}


bool LevelPackager::hasLog() const
{
	std::error_code error;
	return !relative_log_path_.empty() && std::filesystem::is_regular_file(project_directory_ / relative_log_path_, error);
}


const std::string& LevelPackager::getStatus() const
{
	return status_;
}


void LevelPackager::start(std::string_view startup_level, std::span<const std::string> levels)
{
	if (isRunning())
	{
		return;
	}

	succeeded_ = false;
	relative_log_path_.clear();
	level_name_ = utility::translateStringToWString(std::string(startup_level));
	scene_list_.clear();
	for (const std::string& level : levels)
	{
		if (!scene_list_.empty())
		{
			scene_list_ += L'|';
		}
		scene_list_ += utility::translateStringToWString(level);
	}
	const std::wstring package_name = scene_list_.empty() ? L"Deploy-" + level_name_ : L"DeployProject";
	package_directory_ = project_directory_ / L"build/bin/x64" / package_name;
	const std::filesystem::path vswhere = findVswhere();
	std::error_code error;
	if (vswhere.empty() || !std::filesystem::is_regular_file(vswhere, error))
	{
		status_ = "Visual Studio Installer was not found. Install Visual Studio with the C++ desktop workload.";
		return;
	}

	SECURITY_ATTRIBUTES security = { sizeof(security), nullptr, TRUE };
	HANDLE reader = nullptr;
	HANDLE writer = nullptr;
	if (!CreatePipe(&reader, &writer, &security, 0))
	{
		status_ = "Could not prepare Visual Studio discovery.";
		return;
	}
	const HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, nullptr);
	if (input != INVALID_HANDLE_VALUE && SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0))
	{
		process_ = launchHidden(vswhere, project_directory_,
			L"-latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\\Current\\Bin\\amd64\\MSBuild.exe -utf8", writer, input);
	}
	if (input != INVALID_HANDLE_VALUE)
	{
		CloseHandle(input);
	}
	CloseHandle(writer);
	if (!process_)
	{
		CloseHandle(reader);
		status_ = "Could not run Visual Studio discovery.";
		return;
	}
	discovery_output_ = reader;
	status_ = "Finding MSBuild...";
}


void LevelPackager::update()
{
	if (!process_ || WaitForSingleObject(process_, 0) == WAIT_TIMEOUT)
	{
		return;
	}

	DWORD exit_code = EXIT_FAILURE;
	GetExitCodeProcess(process_, &exit_code);
	CloseHandle(process_);
	process_ = nullptr;
	if (discovery_output_)
	{
		std::array<char, 4096> bytes = {};
		DWORD count = 0;
		ReadFile(discovery_output_, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr);
		CloseHandle(discovery_output_);
		discovery_output_ = nullptr;
		std::string path(bytes.data(), count);
		const size_t line_end = path.find_first_of("\r\n");
		if (line_end != std::string::npos)
		{
			path.resize(line_end);
		}
		const std::filesystem::path msbuild(utility::translateStringToWString(path));
		std::error_code error;
		if (exit_code != EXIT_SUCCESS || !msbuild.is_absolute() || !std::filesystem::is_regular_file(msbuild, error))
		{
			status_ = "MSBuild x64 was not found. Install Visual Studio with the C++ desktop workload.";
			return;
		}
		launchBuild(msbuild);
		return;
	}

	std::error_code error;
	succeeded_ = exit_code == EXIT_SUCCESS && std::filesystem::is_regular_file(package_directory_ / executable_name_, error);
	if (succeeded_)
	{
		status_ = "Deploy package is ready.";
	}
	else
	{
		status_ = exit_code == EXIT_SUCCESS ? "MSBuild finished, but the package executable is missing."
			: "Deploy build failed (exit code " + std::to_string(exit_code) + ").";
	}
}


void LevelPackager::openPackageFolder()
{
	if (!openWithShell(package_directory_, project_directory_))
	{
		status_ = "Could not open the package folder.";
	}
}


void LevelPackager::openLog()
{
	if (!openWithShell(project_directory_ / relative_log_path_, project_directory_))
	{
		status_ = "Could not open the build log.";
	}
}


void LevelPackager::runPackage()
{
	if (!openWithShell(package_directory_ / executable_name_, package_directory_))
	{
		status_ = "Could not start the packaged game.";
	}
}


void LevelPackager::launchBuild(const std::filesystem::path& msbuild)
{
	std::error_code error;
	const std::filesystem::path log_directory = L"build/logs";
	std::filesystem::create_directories(project_directory_ / log_directory, error);
	if (error)
	{
		status_ = "Could not create the build log directory.";
		return;
	}

	const std::filesystem::path relative_log = log_directory / (package_directory_.filename().wstring() + L".log");
	std::wstring arguments = L"\"" + solution_.wstring() + L"\" /m:1 /nr:false /p:Configuration=Deploy /p:Platform=x64 "
		L"\"/p:BorealDeployScene=" + level_name_ + L"\" /fl \"/flp:LogFile=" + relative_log.wstring() + L";Encoding=UTF-8\"";
	if (!scene_list_.empty())
	{
		arguments += L" \"/p:BorealDeployLevels=" + scene_list_ + L"\"";
	}
	process_ = launchHidden(msbuild, project_directory_, arguments);
	if (!process_)
	{
		status_ = "Could not start MSBuild.";
		return;
	}
	relative_log_path_ = relative_log;
	status_ = "Building Deploy package...";
}

} // namespace editor
