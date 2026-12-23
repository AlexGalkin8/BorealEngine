#pragma once

#include <engine/core/utility/utility.h>
#include <imgui.h>


namespace engine {

inline constexpr double kBytesPerMiB = 1024.0 * 1024.0;


inline constexpr ImVec4 kNormalMetricColor(0.53f, 0.84f, 0.74f, 1.0f);
inline constexpr ImVec4 kElevatedMetricColor(0.99f, 0.75f, 0.38f, 1.0f);
inline constexpr ImVec4 kCriticalMetricColor(0.97f, 0.49f, 0.42f, 1.0f);


// Scope the Render Graph theme to debug windows without changing the host UI.
class DebugWindowStyle final : public utility::NonCopyable
{
public:
	explicit DebugWindowStyle(ImFont* font);
	~DebugWindowStyle();
};


bool drawProfileButton(const char* label, bool active = false);
bool beginPinnableWindow(const char* name, bool& open, bool& pinned, ImGuiWindowFlags flags = 0);

}  // namespace engine
