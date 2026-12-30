#pragma once

#include <windows.h>

#include <array>


namespace platform::internal {

inline constexpr UINT kToggleFullscreen = WM_APP + 1;
inline constexpr UINT kShowCursor = WM_APP + 2;
using KeyboardState = std::array<BYTE, 256>;

// Called on the input consumer after draining the native thread's events.
void setWindowKeyboardState(const KeyboardState& state);

}  // namespace platform::internal
