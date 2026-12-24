#include <engine/about.h>

#include <engine/core/utility/buildinfo.h>
#include <engine/render/imguibackend.h>

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <string_view>


namespace engine {

// Draw media/boreal.svg in the current ImGui batch without a separate texture.
void drawBorealMark(float size)
{
	ImDrawList& draw = *ImGui::GetWindowDrawList();
	const float height = std::max(size, ImGui::GetFrameHeight());
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const ImVec2 center(origin.x + size / 2.f, origin.y + height / 2.f);
	const float radius = size / 2.f;
	const auto point = [&](float x, float y)
	{
		return ImVec2(center.x + (x - 160.f) * size / 320.f, center.y + (y - 160.f) * size / 320.f);
	};

	const int first = draw.VtxBuffer.Size;
	draw.AddCircleFilled(center, radius, IM_COL32_WHITE);
	ImGui::ShadeVertsLinearColorGradientKeepAlpha(&draw, first, draw.VtxBuffer.Size, point(50, 16), point(122, 104),
		IM_COL32(36, 221, 176, 255), IM_COL32(4, 29, 44, 255));

	draw.PathArcTo(center, radius, IM_PI + 0.161f, IM_PI + 0.644f, 3);
	draw.PathBezierCubicCurveTo(point(92, 50), point(134, 91), point(204, 126));
	draw.PathBezierCubicCurveTo(point(248, 148), point(288, 158), point(318, 136));
	draw.PathLineTo(point(320, 166));
	draw.PathBezierCubicCurveTo(point(281, 201), point(219, 183), point(148, 149));
	draw.PathBezierCubicCurveTo(point(86, 119), point(33, 119), point(0, 160));
	draw.PathFillConcave(IM_COL32(42, 239, 200, 255));

	constexpr ImU32 snow = IM_COL32(240, 250, 255, 255);
	const ImVec2 star[] = {
		point(222, 33), point(233, 59), point(259, 70), point(233, 81),
		point(222, 107), point(211, 81), point(185, 70), point(211, 59)
	};
	draw.AddConcavePolyFilled(star, IM_ARRAYSIZE(star), snow);
	draw.PathLineTo(point(48, 190));
	draw.PathLineTo(point(138, 190));
	draw.PathLineTo(point(175, 224));
	draw.PathLineTo(point(233, 253));
	draw.PathArcTo(center, radius, 0.495f, 2.757f, 14);
	draw.PathFillConcave(snow);
	ImGui::Dummy({ size, height });
}

namespace {

constexpr ImU32 kMint = IM_COL32(117, 223, 194, 255);


void drawBuildField(const char* label, std::string_view value)
{
	ImGui::TextDisabled("%s", label);
	ImGui::SameLine();
	const float width = ImGui::CalcTextSize(value.data(), value.data() + value.size()).x;
	ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, ImGui::GetContentRegionAvail().x - width));
	ImGui::TextUnformatted(value.data(), value.data() + value.size());
}


void drawBuildDetails(float em)
{
	const auto& build = core::getBuildInfo();
	drawBorealMark(4.5f * em);
	ImGui::SameLine(0.f, em);
	ImGui::BeginGroup();
	ImGui::SetCursorPosY(ImGui::GetCursorPosY() + .6f * em);
	{
		const render::ImGuiFontScope title(1.5f);
		ImGui::TextUnformatted("Boreal Engine");
	}
	ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kMint), "%s", build.version.text.data());
	ImGui::SameLine();
	ImGui::TextDisabled("Build %llu", static_cast<unsigned long long>(build.build_number));
	ImGui::EndGroup();

	ImGui::Separator();
	drawBuildField("Configuration", build.configuration);
	drawBuildField("Platform", build.platform);
	drawBuildField("Git revision", build.git_revision.substr(0, 12));
	ImGui::SetItemTooltip("%s", build.git_revision.data());
	ImGui::Separator();
}

}  // namespace


bool drawAboutDialog(bool request_open)
{
	constexpr const char* kTitle = "About Boreal Engine";
	if (request_open) ImGui::OpenPopup(kTitle);
	if (!ImGui::IsPopupOpen(kTitle)) return false;

	const ImGuiViewport& viewport = *ImGui::GetMainViewport();
	const float em = ImGui::GetFontSize();
	const float width = std::min(25.f * em, viewport.WorkSize.x * .96f);
	ImGui::SetNextWindowPos(viewport.GetWorkCenter(), ImGuiCond_Always, { .5f, .5f });
	ImGui::SetNextWindowSizeConstraints({ width, 0 }, { width, viewport.WorkSize.y * .96f });
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { std::round(1.3f * em), std::round(1.2f * em) });
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { .7f * em, .7f * em });
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { .7f * em, .42f * em });
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, .28f * em);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, .65f * em);
	ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(16, 23, 31, 255));
	ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(56, 77, 95, 255));
	ImGui::PushStyleColor(ImGuiCol_Separator, IM_COL32(45, 62, 77, 255));
	ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(232, 242, 250, 255));
	ImGui::PushStyleColor(ImGuiCol_TextDisabled, IM_COL32(161, 183, 202, 255));
	ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(37, 56, 74, 255));
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(49, 78, 100, 255));
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(57, 96, 122, 255));
	constexpr auto kFlags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove;
	if (ImGui::BeginPopupModal(kTitle, nullptr, kFlags))
	{
		drawBuildDetails(em);
		if (ImGui::Button("Copy build info")) ImGui::SetClipboardText(core::getBuildInfo().description.data());
		const float close_width = 5.5f * em;
		ImGui::SameLine();
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, ImGui::GetContentRegionAvail().x - close_width));
		ImGui::PushStyleColor(ImGuiCol_Text, kMint);
		if (ImGui::Button("Close", { close_width, 0 }) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::PopStyleColor();
		ImGui::EndPopup();
	}
	ImGui::PopStyleColor(8);
	ImGui::PopStyleVar(5);
	return true;
}

}  // namespace engine
