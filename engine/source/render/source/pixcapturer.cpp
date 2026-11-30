#include "gpuframecapturebackends.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>

#include <windows.h>
#include <shellapi.h>


namespace render {

namespace {

constexpr wchar_t kPixCapturerLibrary[] = L"WinPixGpuCapturer.dll";

// The Windows implementation of pix3.h forwards the GPU filename to these capturer exports.
struct PixGpuCaptureParameters
{
	PCWSTR file_name;
};

using BeginPixGpuCapture = HRESULT(WINAPI*)(const PixGpuCaptureParameters*);
using EndPixGpuCapture = HRESULT(WINAPI*)();


std::filesystem::path findLatestPixCapturer()
{
	const DWORD size = GetEnvironmentVariableW(L"ProgramFiles", nullptr, 0);
	if (size == 0)
	{
		return {};
	}
	std::wstring program_files(size, L'\0');
	const DWORD length = GetEnvironmentVariableW(L"ProgramFiles", program_files.data(), size);
	if (length == 0 || length >= size)
	{
		return {};
	}
	program_files.resize(length);

	const std::filesystem::path root = std::filesystem::path(program_files) / L"Microsoft PIX";
	std::filesystem::path latest_version;
	std::error_code error;
	for (std::filesystem::directory_iterator entry(root, error), end; !error && entry != end; entry.increment(error))
	{
		const std::filesystem::path version = entry->path().filename();
		std::error_code file_error;
		if (version > latest_version && std::filesystem::is_regular_file(entry->path() / kPixCapturerLibrary, file_error))
		{
			latest_version = version;
		}
	}
	return latest_version.empty() ? std::filesystem::path{} : root / latest_version / kPixCapturerLibrary;
}


class PixCapturer final : public IGpuFrameCapturer
{
public:
	PixCapturer(BeginPixGpuCapture begin_capture, EndPixGpuCapture end_capture, ECaptureToolOpenMode open_mode)
		: begin_capture_(begin_capture)
		, end_capture_(end_capture)
		, open_mode_(open_mode)
	{}

private:
	bool startCapture() override
	{
		std::error_code error;
		const std::filesystem::path temp_path = std::filesystem::temp_directory_path(error);
		if (error)
		{
			LOG_WARNING("PIX", "Could not resolve the capture directory: {}.", error.message());
			return false;
		}

		const std::filesystem::path directory = temp_path / L"BorealEngine" / L"captures";
		std::filesystem::create_directories(directory, error);
		if (error)
		{
			LOG_WARNING("PIX", "Could not create the capture directory: {}.", error.message());
			return false;
		}

		const std::chrono::milliseconds timestamp =
			std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
		capture_path_ = directory / std::format(L"BorealEngine-{}-{}-{}.wpix", GetCurrentProcessId(), timestamp.count(), ++capture_index_);
		const PixGpuCaptureParameters parameters = { capture_path_.c_str() };
		const HRESULT result = begin_capture_(&parameters);
		if (FAILED(result))
		{
			LOG_WARNING("PIX", "Could not start GPU capture (HRESULT 0x{:08X}).", static_cast<uint32_t>(result));
			return false;
		}
		return true;
	}

	void finishCapture() override
	{
		const HRESULT result = end_capture_();
		if (FAILED(result))
		{
			LOG_WARNING("PIX", "Could not finish GPU capture (HRESULT 0x{:08X}).", static_cast<uint32_t>(result));
			return;
		}

		std::error_code error;
		if (!std::filesystem::is_regular_file(capture_path_, error))
		{
			LOG_WARNING("PIX", "Capture finished, but file {} is unavailable.", utility::translateWStringToString(capture_path_.native()));
			return;
		}
		LOG_INFO("PIX", "Frame capture saved to {}.", utility::translateWStringToString(capture_path_.native()));
		if (open_mode_ == ECaptureToolOpenMode::kCapture)
		{
			const HINSTANCE launch_result = ShellExecuteW(nullptr, L"open", capture_path_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
			if (reinterpret_cast<INT_PTR>(launch_result) <= 32)
			{
				LOG_WARNING("PIX", "Could not open the saved capture (ShellExecute error {}).", reinterpret_cast<INT_PTR>(launch_result));
			}
		}
	}

private:
	BeginPixGpuCapture begin_capture_;
	EndPixGpuCapture end_capture_;
	ECaptureToolOpenMode open_mode_;
	std::filesystem::path capture_path_;
	uint32_t capture_index_ = 0;
};

}  // namespace


std::unique_ptr<IGpuFrameCapturer> createPixCapturer(const FrameCaptureSettings& settings)
{
	// The D3D12 capture hooks need the module to stay loaded for the lifetime of the process.
	HMODULE module = GetModuleHandleW(kPixCapturerLibrary);
	if (!module)
	{
		std::error_code error;
		const std::filesystem::path dll_path = settings.tool_path.empty()
			? findLatestPixCapturer() : std::filesystem::absolute(settings.tool_path, error);
		if (error || dll_path.empty())
		{
			LOG_WARNING("PIX", "Could not find WinPixGpuCapturer.dll. Install PIX or pass tool-path. Starting normally.");
			return nullptr;
		}

		module = LoadLibraryExW(dll_path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
		if (!module)
		{
			const DWORD load_error = GetLastError();
			LOG_WARNING("PIX", "Could not load WinPixGpuCapturer.dll (Win32 error {}). Starting normally.", load_error);
			return nullptr;
		}
	}

	const BeginPixGpuCapture begin_capture = reinterpret_cast<BeginPixGpuCapture>(GetProcAddress(module, "BeginProgrammaticGpuCapture"));
	const EndPixGpuCapture end_capture = reinterpret_cast<EndPixGpuCapture>(GetProcAddress(module, "EndProgrammaticGpuCapture"));
	if (!begin_capture || !end_capture)
	{
		LOG_WARNING("PIX", "Could not initialize the PIX GPU capture API. Starting normally.");
		return nullptr;
	}

	LOG_INFO("PIX", "PIX GPU capture API initialized.");
	return std::make_unique<PixCapturer>(begin_capture, end_capture, settings.open_mode);
}

}  // namespace render
