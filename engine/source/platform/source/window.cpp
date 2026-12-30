#include "engine/platform/window.h"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/utility.h>
#include <engine/platform/input.h>

#include "windowmessages.hpp"

#include <windowsx.h>

#include <atomic>
#include <mutex>
#include <semaphore>
#include <thread>
#include <string>
#include <vector>


namespace platform {

struct IWindow::WindowClass final : utility::NonCopyable
{
	~WindowClass()
	{
		if (atom != 0 && !UnregisterClassW(MAKEINTATOM(atom), instance))
		{
			ASSERT_FAIL(L"Failed to unregister window class. Message: %s", utility::getWinApiLastErrorString().c_str());
		}
	}

	HINSTANCE instance = nullptr;
	ATOM atom = 0;
};

struct IWindow::WindowPlacement
{
	WINDOWPLACEMENT placement = { sizeof(WINDOWPLACEMENT) };
	LONG_PTR style = 0;
};

static LRESULT CALLBACK WindowProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

// The owner pumps broadcasts even if the main thread is in Present. Only copied values
// cross the thread boundary. No window API, input callback or rendering work runs under the lock.
struct WindowThread
{
	using Event = std::function<void(IWindow&)>;
	static inline thread_local WindowThread* owner = nullptr;

	void start(IWindow::Desc desc);
	~WindowThread();

	void post(Event event)
	{
		std::lock_guard lock(mutex);
		pending.push_back(std::move(event));
	}

	void captureKeyboard()
	{
		internal::KeyboardState state{};
		if (!GetKeyboardState(state.data())) return;
		std::lock_guard lock(mutex);
		keyboard = state;
	}

	bool drain(IWindow& window)
	{
		internal::KeyboardState state;
		{
			std::lock_guard lock(mutex);
			events.swap(pending);
			state = keyboard;
		}
		for (auto& event : events) event(window);
		events.clear();
		internal::setWindowKeyboardState(state);
		if (close_requested.exchange(false) && window.canClose()) return false;
		return !finished;
	}

	std::mutex mutex;
	std::vector<Event> pending;
	std::vector<Event> events;
	internal::KeyboardState keyboard{};
	std::atomic<bool> close_requested = false;
	std::atomic<bool> fullscreen = false;
	std::atomic<bool> finished = false;
	std::binary_semaphore initialized{ 0 };
	HWND handle = nullptr;
	std::jthread worker;
};


void WindowThread::start(IWindow::Desc desc)
{
	desc.dedicated_thread = false;
	worker = std::jthread([this, desc](std::stop_token stop)
	{
		SetThreadDescription(GetCurrentThread(), L"Window Thread");
		owner = this;
		auto window = IWindow::create(desc);
		if (window)
		{
			handle = static_cast<HWND>(window->getHandle());
			fullscreen = window->isFullscreen();
			captureKeyboard();
		}
		initialized.release();

		MSG message{};
		while (window && !stop.stop_requested() && GetMessageW(&message, nullptr, 0, 0) > 0)
		{
			TranslateMessage(&message);
			DispatchMessageW(&message);
		}
		window.reset();
		owner = nullptr;
		finished = true;
	});
	initialized.acquire();
}


WindowThread::~WindowThread()
{
	if (!worker.joinable()) return;
	worker.request_stop();
	if (handle && !finished)
	{
		PostMessageW(handle, WM_CANCELMODE, 0, 0);
		PostMessageW(handle, WM_NULL, 0, 0);
	}
	worker.join();
}


std::unique_ptr<IWindow> IWindow::create(const Desc& desc)
{
	if (desc.dedicated_thread)
	{
		auto thread = std::make_unique<WindowThread>();
		thread->start(desc);
		if (!thread->handle) return nullptr;

		auto window = std::make_unique<IWindow>(desc, thread->handle);
		window->window_thread_ = std::move(thread);
		if (!window->pumpEvents()) return nullptr;
		return window;
	}

	std::unique_ptr<IWindow> window = std::make_unique<IWindow>(desc, nullptr);
	window->window_class_ = std::make_unique<WindowClass>();
	WindowClass& window_class = *window->window_class_;
	window_class.instance = GetModuleHandleW(nullptr);
	ASSERT_MSG_RETURN_NULL(window_class.instance, L"Failed to get window instance. Message: %s", utility::getWinApiLastErrorString().c_str());

	static std::atomic<uint64_t> next_class_id = 0;
	const std::wstring class_name = L"BorealEngine window class " + std::to_wstring(next_class_id.fetch_add(1, std::memory_order_relaxed));
	WNDCLASSEXW window_class_desc = { sizeof(WNDCLASSEXW) };
	window_class_desc.lpfnWndProc = WindowProc;
	window_class_desc.lpszClassName = class_name.c_str();
	window_class_desc.hInstance = window_class.instance;
	window_class_desc.hIcon = LoadIconW(window_class.instance, L"BOREAL_APPLICATION_ICON");
	if (!window_class_desc.hIcon)
	{
		window_class_desc.hIcon = LoadIconW(nullptr, IDI_WINLOGO);
	}
	window_class_desc.hCursor = LoadCursor(nullptr, IDC_ARROW);
	window_class.atom = RegisterClassExW(&window_class_desc);
	ASSERT_MSG_RETURN_NULL(window_class.atom != 0,
		L"Failed to register window class. Message: %s", utility::getWinApiLastErrorString().c_str());

	RECT window_rect = { 0, 0, static_cast<LONG>(desc.width), static_cast<LONG>(desc.height) };
	ASSERT_MSG_RETURN_NULL(AdjustWindowRectEx(&window_rect, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_OVERLAPPEDWINDOW),
		"Error on adjust window rect");

	const HWND handle = CreateWindowExW(0, MAKEINTATOM(window_class.atom), desc.name.c_str(), WS_OVERLAPPEDWINDOW,
		CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr, window_class.instance, nullptr);
	ASSERT_MSG_RETURN_NULL(handle, L"Failed to create window. Message: %s", utility::getWinApiLastErrorString().c_str());

	window->handle_ = handle;
	SetLastError(ERROR_SUCCESS);
	const LONG_PTR previous_window_data = SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window.get()));
	ASSERT_MSG_RETURN_NULL(previous_window_data != 0 || GetLastError() == ERROR_SUCCESS,
		L"Failed to attach window data. Message: %s", utility::getWinApiLastErrorString().c_str());

	ShowWindow(handle, SW_SHOW);
	if (desc.mode == EMode::kFullscreen)
	{
		window->toggleFullscreen();
		ASSERT_MSG_RETURN_NULL(window->isFullscreen(), "Failed to start in fullscreen mode");
	}

	return window;
}


IWindow::IWindow(const Desc& desc, WindowHandle handle)
	: desc_(desc)
	, handle_(handle)
{
}


IWindow::~IWindow()
{
	if (window_thread_) return;
	const HWND hwnd = static_cast<HWND>(handle_);
	if (!hwnd || !IsWindow(hwnd))
	{
		return;
	}

	if (window_class_)
	{
		// An externally closed HWND can be reused before its wrapper is released.
		if (GetClassLongPtrW(hwnd, GCW_ATOM) != window_class_->atom)
		{
			return;
		}
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
	}

	if (!DestroyWindow(hwnd))
	{
		ASSERT_FAIL(L"Failed to close window. Error code: %s", utility::getWinApiLastErrorString().c_str());
	}

	handle_ = nullptr;
}



bool IWindow::pumpEvents()
{
	if (window_thread_) return window_thread_->drain(*this);

	MSG msg{};
	while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
	{
		if (msg.message == WM_QUIT)
		{
			return false;
		}
		TranslateMessage(&msg);
		DispatchMessage(&msg);
	}

	return true;
}


bool IWindow::isActive() const
{
	HWND hwnd = static_cast<HWND>(handle_);
	if (!hwnd)
	{
		return false;
	}

	return (GetForegroundWindow() == hwnd) && !IsIconic(hwnd);
}


bool IWindow::isFullscreen() const
{
	return window_thread_ ? window_thread_->fullscreen.load() : windowed_placement_ != nullptr;
}


void* IWindow::getHandle() const
{
	return handle_;
}


uint32_t IWindow::getWidth() const
{
	return desc_.width;
}


uint32_t IWindow::getHeight() const
{
	return desc_.height;
}


bool IWindow::consumeResize(uint32_t& out_width, uint32_t& out_height)
{
	if (!has_pending_resize_)
	{
		return false;
	}

	has_pending_resize_ = false;
	out_width = desc_.width;
	out_height = desc_.height;
	return true;
}


float IWindow::getDpiScale() const
{
	return static_cast<float>(GetDpiForWindow(static_cast<HWND>(handle_))) / USER_DEFAULT_SCREEN_DPI;
}


void IWindow::resize(uint32_t new_width, uint32_t new_height)
{
	desc_.width = new_width;
	desc_.height = new_height;
	has_pending_resize_ = true;
}


void IWindow::toggleFullscreen()
{
	HWND hwnd = static_cast<HWND>(handle_);
	if (window_thread_)
	{
		SendMessageW(hwnd, internal::kToggleFullscreen, 0, 0);
		return;
	}
	if (windowed_placement_)
	{
		SetWindowLongPtrW(hwnd, GWL_STYLE, windowed_placement_->style);
		const BOOL restored = SetWindowPlacement(hwnd, &windowed_placement_->placement);
		SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
			SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER);
		ASSERT_MSG_RETURN_VOID(restored, "Failed to restore window placement");
		windowed_placement_.reset();
		return;
	}

	std::unique_ptr<WindowPlacement> saved = std::make_unique<WindowPlacement>();
	ASSERT_MSG_RETURN_VOID(GetWindowPlacement(hwnd, &saved->placement), "Failed to get window placement");
	MONITORINFO monitor = { sizeof(MONITORINFO) };
	ASSERT_MSG_RETURN_VOID(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor),
		"Failed to get fullscreen monitor bounds");

	saved->style = GetWindowLongPtrW(hwnd, GWL_STYLE);
	SetWindowLongPtrW(hwnd, GWL_STYLE, (saved->style & ~(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE)) | WS_POPUP);
	const RECT& bounds = monitor.rcMonitor;
	if (!SetWindowPos(hwnd, HWND_TOP, bounds.left, bounds.top,
		bounds.right - bounds.left, bounds.bottom - bounds.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER))
	{
		SetWindowLongPtrW(hwnd, GWL_STYLE, saved->style);
		SetWindowPlacement(hwnd, &saved->placement);
		ASSERT_MSG(false, "Failed to enter fullscreen");
		return;
	}
	windowed_placement_ = std::move(saved);
}


void IWindow::setCloseCallback(std::function<bool()> callback)
{
	close_callback_ = std::move(callback);
}


bool IWindow::canClose() const
{
	return !close_callback_ || close_callback_();
}


static LRESULT CALLBACK WindowProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	WindowThread* owner = WindowThread::owner;
	switch (uMsg)
	{
	case internal::kToggleFullscreen:
		if (auto* window = reinterpret_cast<IWindow*>(GetWindowLongPtr(hWnd, GWLP_USERDATA)))
		{
			window->toggleFullscreen();
			if (owner) owner->fullscreen = window->isFullscreen();
		}
		return 0;
	case internal::kShowCursor:
		ShowCursor(wParam != 0);
		return 0;
	case WM_SETFOCUS:
	case WM_KILLFOCUS:
	case WM_KEYUP:
	case WM_SYSKEYUP:
		if (owner) owner->captureKeyboard();
		return DefWindowProc(hWnd, uMsg, wParam, lParam);
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
		if (owner) owner->captureKeyboard();
		if ((lParam & (1L << 30)) == 0)
		{
			const auto key = static_cast<uint32_t>(wParam);
			if (owner) owner->post([key](IWindow&) { notifyKeyPress(key); });
			else notifyKeyPress(key);
		}
		return DefWindowProc(hWnd, uMsg, wParam, lParam);
	case WM_LBUTTONDOWN:
	case WM_LBUTTONUP:
	{
		const auto x = static_cast<float>(GET_X_LPARAM(lParam));
		const auto y = static_cast<float>(GET_Y_LPARAM(lParam));
		const bool down = uMsg == WM_LBUTTONDOWN;
		if (owner) owner->post([=](IWindow&) { notifyLeftMouseButton(x, y, down); });
		else notifyLeftMouseButton(x, y, down);
		return DefWindowProc(hWnd, uMsg, wParam, lParam);
	}
	case WM_MOUSEWHEEL:
	{
		const float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA;
		if (owner) owner->post([delta](IWindow&) { notifyMouseWheel(delta); });
		else notifyMouseWheel(delta);
		return 0;
	}
	case WM_CHAR:
		if (owner) owner->post([wParam](IWindow&) { notifyTextInput(static_cast<char16_t>(wParam)); });
		else notifyTextInput(static_cast<char16_t>(wParam));
		return 0;
	case WM_INPUT:
	{
		UINT size = 0;
		if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) == 0 && size > 0)
		{
			std::vector<BYTE> buf(size);
			if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, buf.data(), &size, sizeof(RAWINPUTHEADER)) == size)
			{
				const RAWINPUT* raw = reinterpret_cast<const RAWINPUT*>(buf.data());
				if (raw->header.dwType == RIM_TYPEMOUSE && (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
				{
					const long dx = raw->data.mouse.lLastX;
					const long dy = raw->data.mouse.lLastY;
					if (owner) owner->post([=](IWindow&) { notifyRawMouseInput(dx, dy); });
					else notifyRawMouseInput(dx, dy);
				}
			}
		}
		return DefWindowProc(hWnd, uMsg, wParam, lParam);
	}
	case WM_CREATE:
		break;
	case WM_CLOSE:
	{
		if (owner)
		{
			// Keep the HWND alive until the main thread has released the swap chain.
			owner->close_requested = true;
			return 0;
		}
		const IWindow* window = reinterpret_cast<const IWindow*>(GetWindowLongPtr(hWnd, GWLP_USERDATA));
		if (window && !window->canClose())
		{
			return 0;
		}
		return DefWindowProc(hWnd, uMsg, wParam, lParam);
	}
	case WM_DESTROY:
		// Owner-driven teardown detaches the wrapper first and may be followed by a new window on this thread.
		if (GetWindowLongPtr(hWnd, GWLP_USERDATA) != 0)
		{
			PostQuitMessage(0);
		}
		break;
	case WM_MOVE:
		break;
	case WM_SIZE:
	{
		if (wParam != SIZE_MINIMIZED)
		{
			IWindow* window = reinterpret_cast<IWindow*>(GetWindowLongPtr(hWnd, GWLP_USERDATA));
			if (window)
			{
				const uint32_t width = LOWORD(lParam);
				const uint32_t height = HIWORD(lParam);
				window->resize(width, height);
				if (owner) owner->post([=](IWindow& target) { target.resize(width, height); });
			}
		}
		break;
	}
	case WM_DISPLAYCHANGE:
		break;
	case WM_PAINT:
	{
		PAINTSTRUCT ps{};
		BeginPaint(hWnd, &ps);
		EndPaint(hWnd, &ps);
		return 0;
	}
	case WM_ERASEBKGND:
		return 1;
	default:
		return DefWindowProc(hWnd, uMsg, wParam, lParam);
		break;
	}
	return 0;
}

}  // namespace platform
