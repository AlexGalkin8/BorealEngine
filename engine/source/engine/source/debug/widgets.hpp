#pragma once

#include <engine/core/utility/utility.h>
#include <imgui.h>


namespace engine {

inline constexpr double kBytesPerMiB = 1024.0 * 1024.0;


inline constexpr ImVec4 kNormalMetricColor(0.53f, 0.84f, 0.74f, 1.0f);
inline constexpr ImVec4 kElevatedMetricColor(0.99f, 0.75f, 0.38f, 1.0f);
inline constexpr ImVec4 kCriticalMetricColor(0.97f, 0.49f, 0.42f, 1.0f);


class DebugWindowTitleStyle final : public utility::NonCopyable
{
public:
	DebugWindowTitleStyle()
	{
		ImGui::PushStyleColor(ImGuiCol_TitleBg, ImVec4(0.10f, 0.12f, 0.13f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ImVec4(0.15f, 0.17f, 0.18f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_TitleBgCollapsed, ImVec4(0.10f, 0.12f, 0.13f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.34f, 0.40f, 0.43f, 0.75f));
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.72f, 0.77f, 0.12f));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.62f, 0.72f, 0.77f, 0.24f));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.53f, 0.84f, 0.74f, 0.42f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);  // ImGui draws the title separator with the frame border.
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
	}

	~DebugWindowTitleStyle()
	{
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor(7);
	}
};


bool drawProfileButton(const char* label, bool active = false);
bool beginPinnableWindow(const char* name, bool& open, bool& pinned, ImGuiWindowFlags flags = 0);

}  // namespace engine
