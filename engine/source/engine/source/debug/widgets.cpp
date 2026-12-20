#include "widgets.hpp"
#include <imgui_internal.h>


namespace engine {

bool drawProfileButton(const char* label, bool active)
{
	constexpr ImVec4 kButtonBackgroundColor(0.62f, 0.72f, 0.77f, 0.06f);
	constexpr ImVec4 kButtonBorderColor(0.62f, 0.72f, 0.77f, 0.60f);
	constexpr ImVec4 kButtonActiveBorderColor(0.53f, 0.84f, 0.74f, 0.85f);
	constexpr ImVec4 kButtonHoverColor(0.53f, 0.84f, 0.74f, 0.16f);
	constexpr ImVec4 kButtonPressedColor(0.53f, 0.84f, 0.74f, 0.26f);
	ImGui::PushStyleColor(ImGuiCol_Button, kButtonBackgroundColor);
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kButtonHoverColor);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, kButtonPressedColor);
	ImGui::PushStyleColor(ImGuiCol_Border, active ? kButtonActiveBorderColor : kButtonBorderColor);
	ImGui::PushStyleColor(ImGuiCol_Text, active ? kNormalMetricColor : ImGui::GetStyleColorVec4(ImGuiCol_Text));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
	const bool pressed = ImGui::SmallButton(label);
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(5);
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

	const DebugWindowTitleStyle title_style;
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
