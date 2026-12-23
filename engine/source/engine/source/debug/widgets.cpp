#include "widgets.hpp"
#include <imgui_internal.h>
#include <iterator>


namespace engine {

namespace {

struct StyleColor
{
	ImGuiCol slot;
	ImU32 color;
};

constexpr ImU32 kPanel = IM_COL32(26, 34, 43, 255);
constexpr ImU32 kInset = IM_COL32(16, 21, 27, 255);
constexpr ImU32 kBorder = IM_COL32(52, 65, 78, 255);
constexpr ImU32 kSelected = IM_COL32(39, 57, 74, 255);
constexpr ImU32 kHover = IM_COL32(45, 66, 86, 255);
constexpr ImU32 kAccent = IM_COL32(121, 188, 255, 255);

constexpr StyleColor kWindowColors[] = {
	{ ImGuiCol_Text, IM_COL32(237, 243, 250, 255) },
	{ ImGuiCol_TextDisabled, IM_COL32(159, 179, 198, 255) },
	{ ImGuiCol_WindowBg, kPanel },
	{ ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0) },
	{ ImGuiCol_PopupBg, kInset },
	{ ImGuiCol_TitleBg, kPanel },
	{ ImGuiCol_TitleBgCollapsed, kPanel },
	{ ImGuiCol_TitleBgActive, IM_COL32(32, 43, 54, 255) },
	{ ImGuiCol_Border, kBorder },
	{ ImGuiCol_Separator, kBorder },
	{ ImGuiCol_FrameBg, kInset },
	{ ImGuiCol_FrameBgHovered, kSelected },
	{ ImGuiCol_FrameBgActive, kHover },
	{ ImGuiCol_CheckMark, kAccent },
	{ ImGuiCol_SliderGrab, kAccent },
	{ ImGuiCol_SliderGrabActive, IM_COL32(177, 218, 255, 255) },
	{ ImGuiCol_Button, kInset },
	{ ImGuiCol_ButtonHovered, kHover },
	{ ImGuiCol_ButtonActive, IM_COL32(54, 87, 115, 255) },
	{ ImGuiCol_Header, kSelected },
	{ ImGuiCol_HeaderHovered, kHover },
	{ ImGuiCol_HeaderActive, IM_COL32(54, 87, 115, 255) },
	{ ImGuiCol_Tab, kInset },
	{ ImGuiCol_TabSelected, kSelected },
	{ ImGuiCol_TabHovered, kHover },
	{ ImGuiCol_TabSelectedOverline, kAccent },
	{ ImGuiCol_TabDimmed, kInset },
	{ ImGuiCol_TabDimmedSelected, kSelected },
	{ ImGuiCol_TabDimmedSelectedOverline, kAccent },
	{ ImGuiCol_TableHeaderBg, IM_COL32(37, 54, 72, 255) },
	{ ImGuiCol_TableRowBg, IM_COL32(17, 24, 31, 255) },
	{ ImGuiCol_TableRowBgAlt, IM_COL32(21, 29, 38, 255) },
	{ ImGuiCol_TableBorderStrong, kBorder },
	{ ImGuiCol_TableBorderLight, IM_COL32(39, 51, 64, 255) },
	{ ImGuiCol_ScrollbarBg, kInset },
	{ ImGuiCol_ScrollbarGrab, IM_COL32(66, 84, 101, 255) },
	{ ImGuiCol_ScrollbarGrabHovered, IM_COL32(86, 111, 135, 255) },
	{ ImGuiCol_ScrollbarGrabActive, kAccent }
};

}  // namespace


DebugWindowStyle::DebugWindowStyle(ImFont* font)
{
	ImGui::PushFont(font);
	for (const auto& entry : kWindowColors) ImGui::PushStyleColor(entry.slot, entry.color);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.f);
	ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6.f);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.f);
	ImGui::PushStyleVar(ImGuiStyleVar_GrabRounding, 3.f);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f);
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { 9, 5 });
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 12, 9 });
	ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, { 6, 4 });
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 8, 6 });
}


DebugWindowStyle::~DebugWindowStyle()
{
	ImGui::PopStyleVar(9);
	ImGui::PopStyleColor(static_cast<int>(std::size(kWindowColors)));
	ImGui::PopFont();
}


bool drawProfileButton(const char* label, bool active)
{
	if (!active) return ImGui::SmallButton(label);
	ImGui::PushStyleColor(ImGuiCol_Border, kAccent);
	ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
	ImGui::PushStyleColor(ImGuiCol_Button, kSelected);
	const bool pressed = ImGui::SmallButton(label);
	ImGui::PopStyleColor(3);
	return pressed;
}



static void drawWindowPin(bool& pinned)
{
	ImGuiWindow& window = *ImGui::GetCurrentWindow();
	const ImGuiStyle& style = ImGui::GetStyle();
	const float font_size = ImGui::GetFontSize();
	const ImRect title_bar = window.TitleBarRect();
	const float controls_right = title_bar.Max.x - style.FramePadding.x;
	const float control_spacing = font_size + style.ItemInnerSpacing.x;
	float button_right = controls_right - (window.HasCloseButton ? control_spacing : 0.0f);
	if (!(window.Flags & ImGuiWindowFlags_NoCollapse) && style.WindowMenuButtonPosition == ImGuiDir_Right)
	{
		button_right -= control_spacing;
	}

	constexpr char kLabel[] = "Pin";
	const ImVec2 text_size = ImGui::CalcTextSize(kLabel);
	const float button_left = button_right - text_size.x - 2.0f * style.FramePadding.x;
	const float button_top = title_bar.Min.y + style.FramePadding.y;
	const ImRect button(ImVec2(button_left, button_top), ImVec2(button_right, button_top + font_size));
	if (button_left < title_bar.Min.x + control_spacing + style.FramePadding.x)
	{
		return;
	}

	// ImGui normally clips widgets to the window body after Begin().
	ImRect clip = title_bar;
	clip.ClipWith(window.OuterRectClipped);
	ImGui::PushClipRect(clip.Min, clip.Max, false);
	const ImGuiNavLayer previous_layer = window.DC.NavLayerCurrent;
	window.DC.NavLayerCurrent = ImGuiNavLayer_Menu;
	const ImGuiID id = window.GetID("##DebugWindowPin");
	if (ImGui::ItemAdd(button, id, nullptr, ImGuiItemFlags_NoNavDefaultFocus))
	{
		bool hovered = false;
		bool held = false;
		if (ImGui::ButtonBehavior(button, id, &hovered, &held))
		{
			pinned = !pinned;
			ImGui::MarkIniSettingsDirty();
		}
		const ImGuiCol background = pinned || (held && hovered) ? ImGuiCol_ButtonActive : hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button;
		window.DrawList->AddRectFilled(button.Min, button.Max, ImGui::GetColorU32(background), style.FrameRounding);
		ImGui::RenderNavCursor(button, id, ImGuiNavRenderCursorFlags_Compact);
		const ImVec2 text(button_left + style.FramePadding.x, button_top + (font_size - text_size.y) * 0.5f);
		window.DrawList->AddText(text, ImGui::GetColorU32(ImGuiCol_Text), kLabel);
		ImGui::SetItemTooltip("%s", pinned ? "Unpin this window" : "Keep this window visible when the debug menu is closed");
	}
	window.DC.NavLayerCurrent = previous_layer;
	ImGui::PopClipRect();
}


bool beginPinnableWindow(const char* name, bool& open, bool& pinned, ImGuiWindowFlags flags)
{
	if (flags & ImGuiWindowFlags_NoTitleBar)
	{
		return ImGui::Begin(name, &open, flags);
	}

	const bool draw_contents = ImGui::Begin(name, &open, flags);
	if (!open)
	{
		ImGui::MarkIniSettingsDirty();
	}
	if (open && !ImGui::GetCurrentWindow()->Hidden)
	{
		drawWindowPin(pinned);
	}
	return draw_contents;
}

}  // namespace engine
