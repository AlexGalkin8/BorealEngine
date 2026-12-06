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
static bool parseToolOptions(const std::vector<std::wstring>& arguments, std::wstring& tool_path, render::FrameCaptureSettings* frame_capture)
{
	const auto tool = std::find(arguments.begin(), arguments.end(), L"--tool");
	const auto options_begin = std::next(tool, 2);
	const auto options_end = std::find_if(options_begin, arguments.end(), [](const std::wstring& argument)
	{
		return argument.starts_with(L"--");
	});
	for (auto option = options_begin; option != options_end; ++option)
	{
		if (*option == L"tool-path")
		{
			if (!tool_path.empty() || ++option == options_end || option->empty() ||
				*option == L"tool-path" || *option == L"open-capture-tool")
			{
				LOG_ERROR("Startup", "tool-path expects one path to the selected tool.");
				return false;
			}
			tool_path = *option;
		}
		else if (*option == L"open-capture-tool" && frame_capture)
		{
			if (frame_capture->open_mode != render::ECaptureToolOpenMode::kNone ||
				++option == options_end || (*option != L"live" && *option != L"capture"))
			{
				LOG_ERROR("Startup", "open-capture-tool expects one value: live or capture.");
				return false;
			}
			frame_capture->open_mode = *option == L"live" ? render::ECaptureToolOpenMode::kLive : render::ECaptureToolOpenMode::kCapture;
		}
		else
		{
			LOG_ERROR("Startup", "Unknown tool parameter: {}.", utility::translateWStringToString(*option));
			return false;
		}
	}
	return true;
}
#endif


bool CommandLineHandler::handleCommandLine(StartupOptions& options) const
{
	CommandLineHandler command_line = *this;
	const ECommandLineOptionResult settings_option = command_line.consumeOption(L"--settings", options.settings_file_path);
	if (settings_option == ECommandLineOptionResult::kMissingValue)
	{
		LOG_ERROR("Startup", "--settings requires a file path.");
		return false;
	}
	if (settings_option == ECommandLineOptionResult::kDuplicate)
	{
		LOG_ERROR("Startup", "--settings may be passed only once.");
		return false;
	}

#ifdef BOREAL_DEPLOY
	if (!command_line.getRemainingArguments().empty())
	{
		LOG_ERROR("Startup", "Unsupported argument in Deploy. Use --settings to select a runtime configuration.");
		return false;
	}
#else
	std::wstring tool_name;
	const ECommandLineOptionResult tool_option = command_line.consumeOption(L"--tool", tool_name);
	if (tool_option != ECommandLineOptionResult::kAbsent &&
		(tool_option != ECommandLineOptionResult::kFound || (tool_name != L"renderdoc" && tool_name != L"pix" && tool_name != L"tracy")))
	{
		LOG_ERROR("Startup", "--tool expects one supported tool: renderdoc, pix, or tracy.");
		return false;
	}

	if (tool_option == ECommandLineOptionResult::kAbsent)
	{
		return true;
	}

	if (tool_name == L"tracy")
	{
		if (!parseToolOptions(arguments_, options.tracy_executable, nullptr))
		{
			return false;
		}
		if (options.tracy_executable.empty())
		{
			options.tracy_executable = L"tracy-profiler.exe";
		}
		return true;
	}

	options.frame_capture.tool = tool_name == L"pix" ? render::ECaptureTool::kPix : render::ECaptureTool::kRenderDoc;
	if (!parseToolOptions(arguments_, options.frame_capture.tool_path, &options.frame_capture))
	{
		return false;
	}
	if (options.frame_capture.tool == render::ECaptureTool::kPix && options.frame_capture.open_mode == render::ECaptureToolOpenMode::kLive)
	{
		LOG_ERROR("Startup", "PIX supports open-capture-tool capture. Attach to a running sample from the PIX UI.");
		return false;
	}
#endif
	return true;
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

	value = std::move(*value_it);
	arguments_.erase(option_it, std::next(value_it));
	return ECommandLineOptionResult::kFound;
}

}  // namespace engine
