#include "win32handle.hpp"

#include <windows.h>


namespace editor {

void Win32HandleCloser::operator()(void* handle) const noexcept
{
	CloseHandle(handle);
}


Win32Handle adoptWin32Handle(void* handle) noexcept
{
	return Win32Handle(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}

}  // namespace editor
