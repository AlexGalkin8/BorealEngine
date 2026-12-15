#include "commandlinehandler.h"

#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>
#ifdef BOREAL_PROFILING
#include <engine/core/utility/profilerinterface.h>
#endif

#include <algorithm>
#include <iterator>
#include <utility>

#include <windows.h>
#include <shellapi.h>


namespace engine {

CommandLineHandler CommandLineHandler::fromProcess()
{
	int argc = 0;
	LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	std::vector<std::wstring> result;
	if (!argv)
	{
		return CommandLineHandler(std::move(result));
	}

	result.reserve(static_cast<size_t>(argc));
	for (int i = 0; i < argc; ++i)
	{
		result.emplace_back(argv[i]);
	}

	LocalFree(argv);
	return CommandLineHandler(std::move(result));
}


#ifndef BOREAL_DEPLOY
void CommandLineHandler::launchStartupTools(const StartupOptions& options)
{
	if (options.tracy_executable.empty())
	{
		return;
	}

#ifdef BOREAL_PROFILING
	if (core::IProfiler::get())
	{
		SHELLEXECUTEINFOW launch = {};
		launch.cbSize = sizeof(launch);
		launch.fMask = SEE_MASK_FLAG_NO_UI;
		launch.lpFile = options.tracy_executable.c_str();
		launch.lpParameters = L"-a 127.0.0.1 -p 8086";
		launch.nShow = SW_SHOWNORMAL;
		if (!ShellExecuteExW(&launch))
		{
			const DWORD error = GetLastError();
			LOG_WARNING("Tracy", "Could not launch '{}' (Win32 error {}).", utility::translateWStringToString(options.tracy_executable), error);
		}
		return;
	}
#endif
	LOG_WARNING("Tracy", "Build with BorealUseTracy=true and profiling enabled to launch Tracy.");
}
#endif


CommandLineHandler::CommandLineHandler(std::vector<std::wstring> argv)
	: arguments_(std::move(argv))
{
	if (!arguments_.empty())
	{
		executable_name_ = std::move(arguments_.front());
		arguments_.erase(arguments_.begin());
	}
}


#ifndef BOREAL_DEPLOY
static bool parseToolOptions(const std::vector<std::wstring>& parameters, std::wstring& tool_path, render::FrameCaptureSettings* frame_capture)
{
	for (auto option = parameters.begin(); option != parameters.end(); ++option)
	{
		if (*option == L"tool-path")
		{
			if (!tool_path.empty() || ++option == parameters.end() || option->empty() ||
				*option == L"tool-path" || *option == L"open-capture-tool")
			{
				LOG_WARNING("Startup", "tool-path expects one path to the selected tool.");
				return false;
			}
			tool_path = *option;
		}
		else if (*option == L"open-capture-tool" && frame_capture)
		{
			if (frame_capture->open_mode != render::ECaptureToolOpenMode::kNone ||
				++option == parameters.end() || (*option != L"live" && *option != L"capture"))
			{
				LOG_WARNING("Startup", "open-capture-tool expects one value: live or capture.");
				return false;
			}
			frame_capture->open_mode = *option == L"live" ? render::ECaptureToolOpenMode::kLive : render::ECaptureToolOpenMode::kCapture;
		}
		else
		{
			LOG_WARNING("Startup", "Unknown tool parameter '{}'.", utility::translateWStringToString(*option));
			return false;
		}
	}
	return true;
}

static bool configureStartupTool(std::wstring_view name, const std::vector<std::wstring>& parameters, CommandLineHandler::StartupOptions& options)
{
	if (name == L"tracy")
	{
		if (!parseToolOptions(parameters, options.tracy_executable, nullptr))
		{
			return false;
		}
		if (options.tracy_executable.empty())
		{
			options.tracy_executable = L"tracy-profiler.exe";
		}
		return true;
	}
	if (name != L"pix" && name != L"renderdoc")
	{
		LOG_WARNING("Startup", "Unknown tool '{}'. Supported tools are renderdoc, pix, and tracy.", utility::translateWStringToString(name));
		return false;
	}

	options.frame_capture.tool = name == L"pix" ? render::ECaptureTool::kPix : render::ECaptureTool::kRenderDoc;
	if (!parseToolOptions(parameters, options.frame_capture.tool_path, &options.frame_capture))
	{
		return false;
	}
	if (options.frame_capture.tool == render::ECaptureTool::kPix && options.frame_capture.open_mode == render::ECaptureToolOpenMode::kLive)
	{
		LOG_WARNING("Startup", "PIX supports open-capture-tool capture. Attach to a running sample from the PIX UI.");
		return false;
	}
	return true;
}
#endif


bool CommandLineHandler::handleCommandLine(StartupOptions& options) const
{
	CommandLineHandler command_line = *this;
#ifndef BOREAL_DEPLOY
	std::wstring tool_name;
	std::vector<std::wstring> parameters;
	const ECommandLineOptionResult tool_option = command_line.consumeOption(L"--tool", tool_name, &parameters);
	if (tool_option == ECommandLineOptionResult::kMissingValue)
	{
		LOG_WARNING("Startup", "--tool requires one of renderdoc, pix, or tracy.");
		return false;
	}
	if (tool_option == ECommandLineOptionResult::kDuplicate)
	{
		LOG_WARNING("Startup", "--tool may be passed only once.");
		return false;
	}
#endif

	const ECommandLineOptionResult settings_option = command_line.consumeOption(L"--settings", options.settings_file_path);
	if (settings_option == ECommandLineOptionResult::kMissingValue)
	{
		LOG_WARNING("Startup", "--settings requires a file path.");
		return false;
	}
	if (settings_option == ECommandLineOptionResult::kDuplicate)
	{
		LOG_WARNING("Startup", "--settings may be passed only once.");
		return false;
	}

#ifndef BOREAL_DEPLOY
	if (tool_option == ECommandLineOptionResult::kFound && !configureStartupTool(tool_name, parameters, options))
	{
		return false;
	}
#endif

	const auto& remaining = command_line.getRemainingArguments();
	const auto end = std::find(remaining.begin(), remaining.end(), L"--");
	for (auto argument = remaining.begin(); argument != end; ++argument)
	{
#ifdef BOREAL_DEPLOY
		LOG_WARNING("Startup", "Unsupported startup argument '{}' in Deploy. Use --settings <path>.", utility::translateWStringToString(*argument));
#else
		LOG_WARNING("Startup", "Ignoring unknown startup argument '{}'.", utility::translateWStringToString(*argument));
#endif
	}
#ifdef BOREAL_DEPLOY
	return remaining.begin() == end;
#else
	return true;
#endif
}


bool CommandLineHandler::consumeFlag(std::wstring_view flag)
{
	const std::wstring flag_name(flag);
	const auto options_end = std::find(arguments_.begin(), arguments_.end(), L"--");
	const auto new_end = std::remove(arguments_.begin(), options_end, flag_name);
	if (new_end == options_end)
	{
		return false;
	}

	arguments_.erase(new_end, options_end);
	return true;
}


ECommandLineOptionResult CommandLineHandler::consumeOption(std::wstring_view option, std::wstring& value)
{
	return consumeOption(option, value, nullptr);
}


ECommandLineOptionResult CommandLineHandler::consumeOption(std::wstring_view option, std::wstring& value, std::vector<std::wstring>* parameters)
{
	const auto options_end = std::find(arguments_.begin(), arguments_.end(), L"--");
	const auto option_it = std::find(arguments_.begin(), options_end, option);
	if (option_it == options_end)
	{
		return ECommandLineOptionResult::kAbsent;
	}

	const auto value_it = std::next(option_it);
	if (value_it == options_end || value_it->empty() || value_it->starts_with(L"--"))
	{
		return ECommandLineOptionResult::kMissingValue;
	}
	if (std::find(std::next(value_it), options_end, option) != options_end)
	{
		return ECommandLineOptionResult::kDuplicate;
	}

	const auto parameters_begin = std::next(value_it);
	const auto consumed_end = parameters ? std::find_if(parameters_begin, options_end, [](const std::wstring& argument)
	{
		return argument.starts_with(L"--");
	}) : parameters_begin;
	if (parameters)
	{
		parameters->assign(std::make_move_iterator(parameters_begin), std::make_move_iterator(consumed_end));
	}
	value = std::move(*value_it);
	arguments_.erase(option_it, consumed_end);
	return ECommandLineOptionResult::kFound;
}

}  // namespace engine
