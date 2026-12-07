#pragma once

#include <memory>


namespace editor {

struct Win32HandleCloser
{
	void operator()(void* handle) const noexcept;
};

using Win32Handle = std::unique_ptr<void, Win32HandleCloser>;

Win32Handle adoptWin32Handle(void* handle) noexcept;

}  // namespace editor
