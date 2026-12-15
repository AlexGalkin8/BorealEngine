#pragma once

#ifndef BOREAL_DEPLOY
#include <engine/render/debug/gpuframecapturer.h>
#endif

#include <string>
#include <string_view>
#include <vector>


namespace engine {

enum class ECommandLineOptionResult
{
	kAbsent,
	kFound,
	kMissingValue,
	kDuplicate,
};


class CommandLineHandler
{
public:
	struct StartupOptions
	{
		std::wstring settings_file_path = L"data/settings.json";
#ifndef BOREAL_DEPLOY
		render::FrameCaptureSettings frame_capture;
		std::wstring tracy_executable;
#endif
	};


	static CommandLineHandler fromProcess();
#ifndef BOREAL_DEPLOY
	static void launchStartupTools(const StartupOptions& options);
#endif

	explicit CommandLineHandler(std::vector<std::wstring> argv);

	const std::wstring& getExecutableName() const { return executable_name_; }
	const std::vector<std::wstring>& getRemainingArguments() const { return arguments_; }

	bool handleCommandLine(StartupOptions& options) const;
	bool consumeFlag(std::wstring_view flag);
	ECommandLineOptionResult consumeOption(std::wstring_view option, std::wstring& value);

private:
	ECommandLineOptionResult consumeOption(std::wstring_view option, std::wstring& value, std::vector<std::wstring>* parameters);

private:
	std::wstring executable_name_;
	std::vector<std::wstring> arguments_;
};

}  // namespace engine
