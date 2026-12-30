#pragma once

#include <engine/core/utility/utility.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>


namespace platform {

struct WindowThread;
using WindowHandle = void*;


class IWindow : public utility::NonCopyable
{
public:
	enum class EMode
	{
		kWindow = 0,
		kBorderless,
		kFullscreen
	};

	struct Desc
	{
		std::wstring name = L"BorealEngine";
		EMode mode = EMode::kWindow;
		uint32_t width = 1280;
		uint32_t height = 720;
		// Pump native messages independently of frame submission in a standalone game.
		bool dedicated_thread = false;
	};

public:
	static std::unique_ptr<IWindow> create(const Desc& desc);

	IWindow(const Desc& desc, WindowHandle handle);
	// The native owner tears down the handle before returning from destruction.
	~IWindow();

	// Returns false when quit message was received.
	bool pumpEvents();

	// True when window is foreground and not minimized.
	bool isActive() const;
	bool isFullscreen() const;

	bool hasPendingResize() const { return has_pending_resize_; }
	bool consumeResize(uint32_t& out_width, uint32_t& out_height);

	WindowHandle getHandle() const;

	uint32_t getWidth() const;
	uint32_t getHeight() const;
	float getDpiScale() const;

	void resize(uint32_t new_width, uint32_t new_height);
	void toggleFullscreen();
	void setCloseCallback(std::function<bool()> callback);
	bool canClose() const;

private:
	struct WindowClass;
	struct WindowPlacement;

	std::function<bool()> close_callback_;
	Desc desc_;
	WindowHandle handle_;
	std::unique_ptr<WindowClass> window_class_;
	std::unique_ptr<WindowThread> window_thread_;
	std::unique_ptr<WindowPlacement> windowed_placement_;
	bool has_pending_resize_ = false;
};

}  // namespace platform
