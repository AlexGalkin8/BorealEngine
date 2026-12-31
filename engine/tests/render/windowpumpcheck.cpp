#include <engine/platform/input.h>
#include <engine/platform/window.h>

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>


namespace {

int received = 0;


bool checkInputFile(HWND window)
{
	namespace fs = std::filesystem;
	const auto directory = fs::temp_directory_path() / (L"Boreal \u0421\u043d\u0435\u0433 " + std::to_wstring(GetCurrentProcessId()));
	if (!fs::create_directory(directory)) return false;

	const auto name = L"\u5165\u529b";
	const auto path = directory / (std::wstring(name) + L".json");
	std::ofstream output(path);
	output << R"({"bindings":[{"action":"walk","key":"W"}],"move_speed":9.25,"sprint_multiplier":2.5})";
	output.close();
	auto input = platform::IInput::create(utility::translateWStringToString(directory.wstring()), utility::translateWStringToString(name), window);
	const bool loaded = output.good() && input && input->getFpsCameraSettings().move_speed == 9.25f &&
		input->getFpsCameraSettings().sprint_multiplier == 2.5f;
	fs::remove(path);
	fs::remove(directory);
	return loaded;
}


LRESULT CALLBACK testWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
	if (message == WM_APP || message == WM_KEYDOWN || message == WM_MOUSEMOVE || message == WM_TIMER)
	{
		++received;
		return 17;
	}
	return DefWindowProcW(window, message, wparam, lparam);
}

}  // namespace


int main()
{
	WNDCLASSW desc{};
	desc.hInstance = GetModuleHandleW(nullptr);
	desc.lpszClassName = L"Boreal Window Pump Check";
	desc.lpfnWndProc = testWindowProc;
	if (!RegisterClassW(&desc)) return 1;
	HWND handle = CreateWindowExW(0, desc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, desc.hInstance, nullptr);
	if (!handle) return 2;

	platform::IWindow window({}, handle);
	if (!checkInputFile(handle)) return 13;
	if (!window.pumpEvents()) return 3;

	// Previously observed input must wake an idle check even after PM_NOREMOVE.
	MSG pending{};
	for (UINT message : { WM_APP, WM_KEYDOWN, WM_MOUSEMOVE, WM_TIMER })
	{
		const int before = received;
		if (!PostMessageW(handle, message, 0, 0) || !PeekMessageW(&pending, handle, message, message, PM_NOREMOVE)) return 4;
		if (!window.pumpEvents() || received != before + 1) return 5;
	}

	// Sent messages do not need a corresponding queued message.
	std::atomic<int> result = 0;
	std::jthread sender([&]
	{
		DWORD_PTR reply = 0;
		const bool success = SendMessageTimeoutW(handle, WM_APP, 0, 0, SMTO_BLOCK, 1500, &reply) != 0;
		result = success && reply == 17 ? 1 : -1;
	});
	while (result == 0)
	{
		if (!window.pumpEvents()) return 6;
		Sleep(1);
	}
	if (result != 1) return 7;

	const int before = received;
	if (!SetTimer(handle, 1, 16, nullptr)) return 8;
	for (int attempt = 0; attempt < 100 && received == before; ++attempt)
	{
		Sleep(5);
		if (!window.pumpEvents()) return 9;
	}
	KillTimer(handle, 1);
	if (received == before) return 10;

	if (!PostMessageW(handle, WM_CLOSE, 0, 0) || !window.pumpEvents() || IsWindow(handle)) return 11;
	PostQuitMessage(0);
	if (window.pumpEvents()) return 12;
	std::puts("Window pump OK");
	return 0;
}
