#include "editorworkspace.h"
#include "levelstorage.h"

#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>
#include <engine/math/math_utils.h>
#include <engine/platform/window.h>
#include <engine/render/renderer.h>
#include <engine/render/interface/texture.h>
#include <engine/scene/camera.h>
#include <engine/scene/common.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>

#include <imgui.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <vector>

#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>


namespace editor
{
namespace {

constexpr char kLevelLoadingPopup[] = "Level Loading";
constexpr float kSplitterWidth = 10.0f;
constexpr float kFontSize = 17.0f;
constexpr float kMinScaleMagnitude = 0.001f;


bool projectViewportPosition(const math::Matrix4x4& view_projection, const math::Vector3& position,
	const ImVec2& minimum, const ImVec2& maximum, ImVec2& screen)
{
	const math::Vector4 clip = view_projection * math::Vector4(position.x, position.y, position.z, 1.0f);
	if (!(clip.w > 0.0f && clip.z >= 0.0f && clip.z <= clip.w))
	{
		return false;
	}
	screen.x = minimum.x + (clip.x / clip.w * 0.5f + 0.5f) * (maximum.x - minimum.x);
	screen.y = minimum.y + (0.5f - clip.y / clip.w * 0.5f) * (maximum.y - minimum.y);
	return std::isfinite(screen.x) && std::isfinite(screen.y);
}


bool projectViewportSegment(const math::Matrix4x4& view_projection, const math::Vector3& start, const math::Vector3& end,
	const ImVec2& minimum, const ImVec2& maximum, ImVec2& screen_start, ImVec2& screen_end)
{
	const math::Vector4 a = view_projection * math::Vector4(start.x, start.y, start.z, 1.0f);
	const math::Vector4 b = view_projection * math::Vector4(end.x, end.y, end.z, 1.0f);
	const float distances_a[] = { a.w + a.x, a.w - a.x, a.w + a.y, a.w - a.y, a.z, a.w - a.z };
	const float distances_b[] = { b.w + b.x, b.w - b.x, b.w + b.y, b.w - b.y, b.z, b.w - b.z };
	float first = 0.0f;
	float last = 1.0f;

	// Clip in homogeneous space before dividing by W, including edges that cross the near plane.
	for (size_t plane = 0; plane < std::size(distances_a); ++plane)
	{
		const float d0 = distances_a[plane];
		const float d1 = distances_b[plane];
		if (d0 < 0.0f && d1 < 0.0f)
		{
			return false;
		}
		if (d0 < 0.0f)
		{
			first = std::max(first, d0 / (d0 - d1));
		}
		else if (d1 < 0.0f)
		{
			last = std::min(last, d0 / (d0 - d1));
		}
	}
	if (first > last)
	{
		return false;
	}
	const math::Vector4 clipped_start = a + (b - a) * first;
	const math::Vector4 clipped_end = a + (b - a) * last;
	if (!(clipped_start.w > 0.0f && clipped_end.w > 0.0f))
	{
		return false;
	}

	const auto to_screen = [&](const math::Vector4& clip)
	{
		return ImVec2(minimum.x + (clip.x / clip.w * 0.5f + 0.5f) * (maximum.x - minimum.x),
			minimum.y + (0.5f - clip.y / clip.w * 0.5f) * (maximum.y - minimum.y));
	};
	screen_start = to_screen(clipped_start);
	screen_end = to_screen(clipped_end);
	return true;
}


bool matchesOutlinerSearch(std::string_view label, std::string_view query)
{
	return query.empty() || std::search(label.begin(), label.end(), query.begin(), query.end(), [](unsigned char lhs, unsigned char rhs)
	{
		return std::tolower(lhs) == std::tolower(rhs);
	}) != label.end();
}


std::vector<uint8_t> filterModelNodes(const scene::StaticMeshActor& actor, std::string_view query)
{
	const std::vector<asset::ModelNode>& nodes = actor.getModelNodes();
	std::vector<uint8_t> visible(nodes.size(), 0);
	std::vector<uint8_t> matched(nodes.size(), 0);
	for (size_t index = 0; index < nodes.size(); ++index)
	{
		const asset::ModelNode& node = nodes[index];
		const bool parent_matched = node.parent_index != asset::ModelNode::kNoParent && matched[node.parent_index];
		matched[index] = parent_matched || matchesOutlinerSearch(node.name.empty() ? "Unnamed node" : node.name, query);
		visible[index] = matched[index];
	}
	// Importers store parents before their children.
	for (size_t index = nodes.size(); index > 0; --index)
	{
		const uint32_t parent = nodes[index - 1].parent_index;
		if (visible[index - 1] && parent != asset::ModelNode::kNoParent)
		{
			visible[parent] = 1;
		}
	}
	return visible;
}


bool drawVectorControl(const char* label, math::Vector3& value, float speed)
{
	float values[] = { value.x, value.y, value.z };
	if (ImGui::DragFloat3(label, values, speed) && std::isfinite(values[0]) && std::isfinite(values[1]) && std::isfinite(values[2]))
	{
		value = { values[0], values[1], values[2] };
		return true;
	}
	return false;
}


bool isFinite(const float (&values)[3])
{
	return std::isfinite(values[0]) && std::isfinite(values[1]) && std::isfinite(values[2]);
}



std::filesystem::path browseModelFile()
{
	std::wstring filename(32768, L'\0');
	OPENFILENAMEW options = {};
	options.lStructSize = sizeof(options);
	options.hwndOwner = GetActiveWindow();
	options.lpstrFilter = L"Model files (*.glb;*.gltf;*.obj;*.fbx)\0*.glb;*.gltf;*.obj;*.fbx\0";
	options.lpstrFile = filename.data();
	options.nMaxFile = static_cast<DWORD>(filename.size());
	options.lpstrTitle = L"Add model to scene";
	options.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
	return GetOpenFileNameW(&options) ? std::filesystem::path(filename.c_str()) : std::filesystem::path{};
}


bool isLevelNameValid(std::string_view name)
{
	return !name.empty() && name.front() != ' ' && name.back() != ' ' &&
		name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_ -") == std::string_view::npos;
}


std::filesystem::path getLevelPath(std::string_view data_root, const std::string& name)
{
	return std::filesystem::path(data_root) / scene::kScenesDirectory / name / (name + ".json");
}


bool createLevelFile(const std::filesystem::path& path, const std::string& name)
{
	std::error_code error;
	if (!std::filesystem::create_directories(path.parent_path(), error))
	{
		return false;
	}

	std::ofstream file(path);
	file << "{\n  \"name\": \"" << name << "\",\n  \"models\": [],\n"
		"  \"camera\": { \"type\": \"fps\", \"eye\": [0, 2, -5], \"target\": [0, 0, 0] }\n}\n";
	file.close();
	if (file)
	{
		return true;
	}

	std::filesystem::remove(path, error);
	std::filesystem::remove(path.parent_path(), error);
	return false;
}


bool drawTransformRow(const char* label, float (&values)[3], const char* format)
{
	ImGui::TableNextRow();
	ImGui::TableNextColumn();
	ImGui::AlignTextToFramePadding();
	ImGui::TextUnformatted(label);
	ImGui::PushID(label);
	bool changed = false;
	for (int axis = 0; axis < 3; ++axis)
	{
		ImGui::TableNextColumn();
		ImGui::PushID(axis);
		ImGui::SetNextItemWidth(-1.0f);
		changed |= ImGui::InputFloat("##value", &values[axis], 0.0f, 0.0f, format);
		ImGui::PopID();
	}
	ImGui::PopID();
	return changed;
}

} // namespace


EditorWorkspace::EditorWorkspace(const std::filesystem::path& settings_path, const std::filesystem::path& project)
	: settings_path_(settings_path)
	, level_packager_(project)
{
}


bool EditorWorkspace::confirmClose(const scene::Scene& scene, std::string_view level_name)
{
	if (!hasUnsavedChanges() || active_scene_name_ != level_name)
	{
		return true;
	}

	const int choice = MessageBoxW(GetActiveWindow(), L"Save changes to the current level before closing?", L"Boreal Editor",
		MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON3);
	if (choice == IDYES)
	{
		return saveActiveLevel(scene);
	}
	return choice == IDNO;
}


void EditorWorkspace::configureWindow(const platform::IWindow& window)
{
	const HWND handle = static_cast<HWND>(window.getHandle());
	const BOOL dark_title = TRUE;
	const COLORREF caption = RGB(19, 23, 28);
	const COLORREF border = RGB(51, 61, 74);
	const COLORREF text = RGB(224, 232, 242);
	DwmSetWindowAttribute(handle, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_title, sizeof(dark_title));
	DwmSetWindowAttribute(handle, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
	DwmSetWindowAttribute(handle, DWMWA_BORDER_COLOR, &border, sizeof(border));
	DwmSetWindowAttribute(handle, DWMWA_TEXT_COLOR, &text, sizeof(text));
}


void EditorWorkspace::configureGui(float dpi_scale)
{
	dpi_scale_ = std::max(1.0f, dpi_scale);
	sidebar_width_ *= dpi_scale_;
	ImGuiStyle& style = ImGui::GetStyle();
	style.WindowPadding = { 11.0f, 9.0f };
	style.FramePadding = { 6.0f, 4.0f };
	style.ItemSpacing = { 7.0f, 6.0f };
	style.CellPadding = { 3.0f, 3.0f };
	style.FrameRounding = 4.0f;
	style.ChildRounding = 5.0f;
	style.PopupRounding = 5.0f;
	style.ScrollbarRounding = 4.0f;
	style.ScrollbarSize = 12.0f;
	style.SeparatorTextPadding = { 0.0f, 5.0f };
	style.ScaleAllSizes(dpi_scale_);

	ImVec4* colors = style.Colors;
	colors[ImGuiCol_Text] = { 0.88f, 0.91f, 0.95f, 1.0f };
	colors[ImGuiCol_TextDisabled] = { 0.58f, 0.64f, 0.71f, 1.0f };
	colors[ImGuiCol_WindowBg] = { 0.075f, 0.09f, 0.11f, 1.0f };
	colors[ImGuiCol_ChildBg] = { 0.105f, 0.12f, 0.145f, 1.0f };
	colors[ImGuiCol_PopupBg] = { 0.13f, 0.15f, 0.18f, 1.0f };
	colors[ImGuiCol_Border] = { 0.20f, 0.24f, 0.29f, 1.0f };
	colors[ImGuiCol_FrameBg] = { 0.15f, 0.18f, 0.22f, 1.0f };
	colors[ImGuiCol_FrameBgHovered] = { 0.21f, 0.27f, 0.33f, 1.0f };
	colors[ImGuiCol_FrameBgActive] = { 0.23f, 0.33f, 0.42f, 1.0f };
	colors[ImGuiCol_Button] = colors[ImGuiCol_FrameBg];
	colors[ImGuiCol_ButtonHovered] = colors[ImGuiCol_FrameBgHovered];
	colors[ImGuiCol_ButtonActive] = { 0.19f, 0.44f, 0.56f, 1.0f };
	colors[ImGuiCol_Header] = { 0.15f, 0.34f, 0.43f, 1.0f };
	colors[ImGuiCol_HeaderHovered] = { 0.18f, 0.29f, 0.36f, 1.0f };
	colors[ImGuiCol_HeaderActive] = colors[ImGuiCol_ButtonActive];
	colors[ImGuiCol_TableHeaderBg] = colors[ImGuiCol_ChildBg];
	colors[ImGuiCol_Separator] = colors[ImGuiCol_Border];
	colors[ImGuiCol_SeparatorHovered] = { 0.35f, 0.72f, 0.81f, 1.0f };
	colors[ImGuiCol_SeparatorActive] = colors[ImGuiCol_SeparatorHovered];
	colors[ImGuiCol_CheckMark] = colors[ImGuiCol_SeparatorHovered];
	colors[ImGuiCol_TextSelectedBg] = { 0.20f, 0.50f, 0.60f, 0.55f };

	ImGuiIO& io = ImGui::GetIO();
	const std::filesystem::path executable_dir(utility::getExecutableDirectory());
	const std::filesystem::path font = executable_dir / L"fonts/SourceSans3-Regular.ttf";
	std::error_code error;
	if (std::filesystem::is_regular_file(font, error))
	{
		const std::string path = utility::translateWStringToString(font.wstring());
		io.FontDefault = io.Fonts->AddFontFromFileTTF(path.c_str(), kFontSize * dpi_scale_, nullptr, io.Fonts->GetGlyphRangesCyrillic());
	}
	else
	{
		LOG_WARNING("Editor", "Source Sans 3 was not found. Using the built-in ImGui font.");
		ImFontConfig config = {};
		config.SizePixels = kFontSize * dpi_scale_;
		io.FontDefault = io.Fonts->AddFontDefault(&config);
	}

	wchar_t windows_directory[MAX_PATH] = {};
	const UINT directory_length = GetWindowsDirectoryW(windows_directory, MAX_PATH);
	if (directory_length > 0 && directory_length < MAX_PATH)
	{
		const std::filesystem::path japanese_font = std::filesystem::path(windows_directory) / L"Fonts/YuGothR.ttc";
		if (std::filesystem::is_regular_file(japanese_font, error))
		{
			ImFontConfig config = {};
			config.MergeMode = true;
			const std::string path = utility::translateWStringToString(japanese_font.wstring());
			io.Fonts->AddFontFromFileTTF(path.c_str(), kFontSize * dpi_scale_, &config, io.Fonts->GetGlyphRangesJapanese());
		}
	}
}


engine::IViewportHost::Frame EditorWorkspace::beginViewport(bool playing, bool fullscreen, const Levels& levels, const scene::Scene& scene)
{
	level_packager_.update();
	fullscreen_viewport_ = fullscreen;
	if (fullscreen_viewport_)
	{
		const ImGuiViewport& main_viewport = *ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(main_viewport.Pos);
		ImGui::SetNextWindowSize(main_viewport.Size);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		ImGui::Begin("Fullscreen Play", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
			ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
		ImGui::PopStyleVar(2);
		Frame frame = {};
		frame.size = { static_cast<uint32_t>(main_viewport.Size.x), static_cast<uint32_t>(main_viewport.Size.y) };
		viewport_size_ = frame.size;
		return frame;
	}

	active_level_path_ = getLevelPath(levels.data_root, std::string(levels.active));
	if (active_scene_name_ != levels.active)
	{
		active_scene_name_ = levels.active;
		reveal_selection_ = false;
		isolate_selected_mesh_ = false;
		outliner_ = loadOutlinerLayout(active_level_path_, scene);
		folder_dialog_requested_ = false;
		scene_selection_ = ESceneSelection::kNone;
		selection_.reset();
		selected_node_index_ = asset::ModelNode::kNoParent;
		model_error_.clear();
		scene_modified_ = false;
		edits_.clear();
		edit_cursor_ = 0;
		saved_edit_revision_ = 0;
		gesture_open_ = false;
	}
	ImGuizmo::BeginFrame();
	const ImGuiViewport& main_viewport = *ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(main_viewport.WorkPos);
	ImGui::SetNextWindowSize(main_viewport.WorkSize);
	constexpr ImGuiWindowFlags kWorkspaceFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_MenuBar;
	ImGui::Begin("Editor Workspace", nullptr, kWorkspaceFlags);
	Frame frame = {};
	drawMenuBar(playing, levels, scene, frame);
	drawLevelDialogs(levels, scene, frame);
	drawLevelLoadingWindow(levels, frame.scene_name);
	drawPackageDialogs(levels, scene);

	const float workspace_width = ImGui::GetContentRegionAvail().x;
	const float min_sidebar_width = std::min(220.0f * dpi_scale_, workspace_width * 0.35f);
	const float max_sidebar_width = std::max(min_sidebar_width, workspace_width * 0.55f);
	sidebar_width_ = std::clamp(sidebar_width_, min_sidebar_width, max_sidebar_width);
	const float spacing = 2.0f * ImGui::GetStyle().ItemSpacing.x;
	const float viewport_width = std::max(1.0f, workspace_width - sidebar_width_ - kSplitterWidth * dpi_scale_ - spacing);
	const bool visible = ImGui::BeginChild("Viewport", ImVec2(viewport_width, 0.0f), ImGuiChildFlags_Borders,
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
	if (visible)
	{
		const EPlayRequest toolbar_request = drawViewportToolbar(playing);
		if (toolbar_request != EPlayRequest::kNone)
		{
			frame.play_request = toolbar_request;
		}
		if (frame.play_request == EPlayRequest::kPlay)
		{
			ImGui::SetWindowFocus();
		}
		const ImVec2 size = ImGui::GetContentRegionAvail();
		frame.size = { static_cast<uint32_t>(std::max(0.0f, size.x)), static_cast<uint32_t>(std::max(0.0f, size.y)) };
	}

	viewport_size_ = frame.size;
	return frame;
}


bool EditorWorkspace::drawViewport(const render::ITexture* texture, scene::Scene& scene, scene::Camera& camera, bool playing)
{
	if (fullscreen_viewport_)
	{
		if (texture)
		{
			ImGui::Image(reinterpret_cast<ImTextureID>(texture),
				ImVec2(static_cast<float>(viewport_size_.width), static_cast<float>(viewport_size_.height)));
			const ImVec2 minimum = ImGui::GetItemRectMin();
			viewport_min_ = { minimum.x, minimum.y };
		}
		ImGui::End();
		return playing;
	}

	if (!playing)
	{
		applyEditHistory(scene);
	}

	viewport_draw_list_ = nullptr;
	pick_x_ = UINT32_MAX;
	pick_y_ = UINT32_MAX;
	bool viewport_hovered = false;
	bool gizmo_active = false;
	bool play_input_active = false;
	if (texture && viewport_size_.width > 0 && viewport_size_.height > 0)
	{
		const ImVec2 image_size(static_cast<float>(viewport_size_.width), static_cast<float>(viewport_size_.height));
		ImGui::Image(reinterpret_cast<ImTextureID>(texture), image_size);
		viewport_hovered = ImGui::IsItemHovered();
		const ImVec2 minimum = ImGui::GetItemRectMin();
		const ImVec2 maximum = ImGui::GetItemRectMax();
		viewport_min_ = { minimum.x, minimum.y };
		viewport_max_ = { maximum.x, maximum.y };
		if (!playing)
		{
			viewport_draw_list_ = ImGui::GetWindowDrawList();
		}
		const std::shared_ptr<scene::StaticMeshActor> actor = selection_.lock();
		if (!playing && actor && !camera_active_ && debug_view_ == render::EDebugRenderView::kFinal)
		{
			gizmo_active = selected_node_index_ == asset::ModelNode::kNoParent
				? drawGizmo(*actor, camera) : drawModelNodeGizmo(*actor, camera);
		}
		if (!playing && show_light_guides_ && debug_view_ == render::EDebugRenderView::kFinal)
		{
			drawPointLightGuides(scene, camera);
			if (scene_selection_ == ESceneSelection::kDirectionalLight)
			{
				gizmo_active = drawDirectionalLightGuide(scene.getDirectionalLight(), camera);
			}
		}
		if (!playing && !camera_active_ && debug_view_ == render::EDebugRenderView::kFinal &&
			scene_selection_ == ESceneSelection::kPointLight && gizmo_operation_ == EGizmoOperation::kMove)
		{
			std::vector<scene::PointLight>& lights = scene.getPointLights();
			if (selected_light_index_ < lights.size())
			{
				gizmo_active = drawPointLightGizmo(lights[selected_light_index_], camera);
			}
		}
		if (!playing && !camera_active_ && !gizmo_active && viewport_hovered && debug_view_ == render::EDebugRenderView::kFinal &&
			ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsMouseDown(ImGuiMouseButton_Right))
		{
			const ImVec2 mouse = ImGui::GetMousePos();
			const float x = (mouse.x - viewport_min_.x) / image_size.x;
			const float y = (mouse.y - viewport_min_.y) / image_size.y;
			if (x >= 0.0f && x < 1.0f && y >= 0.0f && y < 1.0f)
			{
				pick_x_ = static_cast<uint32_t>(x * static_cast<float>(texture->getWidth()));
				pick_y_ = static_cast<uint32_t>(y * static_cast<float>(texture->getHeight()));
			}
		}
		if (playing)
		{
			play_input_active = ImGui::IsWindowFocused();
		}
	}
	ImGui::EndChild();

	if (playing || !texture || !ImGui::IsMouseDown(ImGuiMouseButton_Right))
	{
		camera_active_ = false;
	}
	else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
	{
		camera_active_ = viewport_hovered && !gizmo_active;
	}

	ImGui::SameLine();
	ImGui::InvisibleButton("Resize sidebar", ImVec2(kSplitterWidth * dpi_scale_, std::max(1.0f, ImGui::GetContentRegionAvail().y)));
	if (ImGui::IsItemActive())
	{
		sidebar_width_ -= ImGui::GetIO().MouseDelta.x;
	}
	const bool splitter_hovered = ImGui::IsItemHovered() || ImGui::IsItemActive();
	const ImVec2 grip_min = ImGui::GetItemRectMin();
	const ImVec2 grip_max = ImGui::GetItemRectMax();
	const float grip_center = (grip_min.x + grip_max.x) * 0.5f;
	const ImGuiCol grip_color = splitter_hovered ? ImGuiCol_SeparatorHovered : ImGuiCol_Separator;
	ImGui::GetWindowDrawList()->AddLine(ImVec2(grip_center, grip_min.y), ImVec2(grip_center, grip_max.y), ImGui::GetColorU32(grip_color));
	if (splitter_hovered)
	{
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
	}

	ImGui::SameLine();
	ImGui::BeginChild("Sidebar");
	const float outliner_height = std::max(1.0f, ImGui::GetContentRegionAvail().y * 0.45f);
	ImGui::BeginChild("Outliner", ImVec2(0.0f, outliner_height), ImGuiChildFlags_Borders);
	ImGui::BeginDisabled(playing);
	const std::shared_ptr<scene::StaticMeshActor> selected_actor = drawOutliner(scene);
	ImGui::EndDisabled();
	ImGui::EndChild();

	ImGui::BeginChild("Details", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
	ImGui::SeparatorText("Details");
	ImGui::BeginDisabled(playing);
	if (selected_actor)
	{
		drawDetails(*selected_actor);
	}
	else if (scene_selection_ != ESceneSelection::kNone)
	{
		drawSceneDetails(scene);
	}
	else
	{
		ImGui::TextDisabled("Select an object in Outliner.");
	}
	ImGui::EndDisabled();
	ImGui::EndChild();
	ImGui::EndChild();
	const ImGuiIO& io = ImGui::GetIO();
	// The text queue also catches a short tap whose key-down state fell between input polls.
	const bool typed_focus_key = std::find(io.InputQueueCharacters.begin(), io.InputQueueCharacters.end(), 'f') != io.InputQueueCharacters.end();
	const bool focus_shortcut = !io.WantTextInput && !ImGui::IsAnyItemActive() &&
		!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) &&
		(ImGui::IsKeyPressed(ImGuiKey_F, false) || typed_focus_key) && io.KeyMods == ImGuiMod_None;
	if (!playing && texture && !camera_active_ && (focus_requested_ || focus_shortcut))
	{
		focusSelection(scene, camera);
	}
	focus_requested_ = false;
	if (gesture_gizmo_ ? !ImGui::IsMouseDown(ImGuiMouseButton_Left) : !ImGui::IsAnyItemActive())
	{
		gesture_open_ = false;
	}
	ImGui::End();
	return playing ? play_input_active : camera_active_;
}


render::ViewportRenderSettings EditorWorkspace::getViewportRenderSettings() const
{
	render::ViewportRenderSettings settings;
	settings.debug_view = debug_view_;
	settings.pick_x = pick_x_;
	settings.pick_y = pick_y_;
	if (isolate_selected_mesh_)
	{
		settings.isolated_actor = selection_.lock();
		settings.isolated_node = selected_node_index_;
	}
	return settings;
}


void EditorWorkspace::applyViewportPick(const render::ViewportPick& pick)
{
	if (pick.actor)
	{
		selectActor(pick.actor);
		selected_node_index_ = pick.node;
		outliner_search_.fill('\0');
		reveal_selection_ = true;
	}
	else
	{
		selection_.reset();
		selected_node_index_ = asset::ModelNode::kNoParent;
		scene_selection_ = ESceneSelection::kNone;
		reveal_selection_ = false;
	}
}


void EditorWorkspace::drawShadowCoverage(std::span<const render::DirectionalShadowVolume> volumes, const scene::Camera& camera)
{
	if (!viewport_draw_list_ || !show_shadow_coverage_ || debug_view_ != render::EDebugRenderView::kFinal)
	{
		return;
	}

	const ImVec2 minimum(viewport_min_.x, viewport_min_.y);
	const ImVec2 maximum(viewport_max_.x, viewport_max_.y);
	ImDrawList& draw_list = *viewport_draw_list_;
	draw_list.PushClipRect(minimum, maximum, true);
	ImFont* font = ImGui::GetFont();
	const float font_size = ImGui::GetFontSize();
	const ImU32 colors[] = { IM_COL32(255, 211, 100, 255), IM_COL32(107, 230, 173, 255), IM_COL32(122, 180, 255, 255) };
	float label_y = minimum.y + 8.0f * dpi_scale_;
	const float label_x = minimum.x + 10.0f * dpi_scale_;

	for (size_t index = 0; index < volumes.size(); ++index)
	{
		const render::DirectionalShadowVolume& volume = volumes[index];
		const math::Matrix4x4& matrix = volume.view_projection;
		const math::Vector3 row_x(matrix.at(0, 0), matrix.at(0, 1), matrix.at(0, 2));
		const math::Vector3 row_y(matrix.at(1, 0), matrix.at(1, 1), matrix.at(1, 2));
		const math::Vector3 row_z(matrix.at(2, 0), matrix.at(2, 1), matrix.at(2, 2));
		const math::Vector3 yz = row_y.cross(row_z);
		const float determinant = row_x.dot(yz);
		if (!std::isfinite(determinant) || determinant == 0.0f)
		{
			continue;
		}

		// The inverse of the orthographic light transform maps the D3D clip box to the shadow map's world volume.
		const math::Vector3 clip_x = yz / determinant;
		const math::Vector3 clip_y = row_z.cross(row_x) / determinant;
		const math::Vector3 clip_z = row_x.cross(row_y) / determinant;
		const math::Vector3 origin = clip_x * -matrix.at(0, 3) + clip_y * -matrix.at(1, 3) + clip_z * -matrix.at(2, 3);
		math::Vector3 corners[8];
		for (uint32_t corner = 0; corner < 8; ++corner)
		{
			corners[corner] = origin + clip_x * ((corner & 1) ? 1.0f : -1.0f) +
				clip_y * ((corner & 2) ? 1.0f : -1.0f) + clip_z * ((corner & 4) ? 1.0f : 0.0f);
		}
		const ImU32 color = colors[index % std::size(colors)];
		for (uint32_t corner = 0; corner < 8; ++corner)
		{
			for (const uint32_t bit : { 1u, 2u, 4u })
			{
				ImVec2 start;
				ImVec2 end;
				if ((corner & bit) == 0 && projectViewportSegment(camera.getViewProjectionMatrix(),
					corners[corner], corners[corner | bit], minimum, maximum, start, end))
				{
					draw_list.AddLine(start, end, color, 1.5f * dpi_scale_);
				}
			}
		}
		const std::string label = volumes.size() == 1 ? "Directional shadow map" :
			std::format("Cascade {}  |  Far {:.1f}", index + 1, volume.split_far);
		draw_list.AddText(font, font_size, { label_x + 1.0f, label_y + 1.0f }, IM_COL32(0, 0, 0, 255), label.c_str());
		draw_list.AddText(font, font_size, { label_x, label_y }, color, label.c_str());
		label_y += font_size + 2.0f * dpi_scale_;
	}
	if (volumes.empty())
	{
		draw_list.AddText(font, font_size, { label_x, label_y }, IM_COL32(205, 205, 205, 255), "Directional shadows inactive");
	}
	draw_list.PopClipRect();
	viewport_draw_list_ = nullptr;
}


void EditorWorkspace::recordEdit(const char* label, EditAction undo, EditAction redo, bool merge)
{
	if (merge && edit_cursor_ != 0 && edit_cursor_ == edits_.size())
	{
		edits_.back().redo = std::move(redo);
		edits_.back().revision = next_edit_revision_++;
		return;
	}

	edits_.resize(edit_cursor_);
	edits_.push_back({ label, std::move(undo), std::move(redo), next_edit_revision_++ });
	edit_cursor_ = edits_.size();
}


void EditorWorkspace::recordActorTransform(const math::Transform& before, const math::Transform& after, bool gizmo)
{
	const std::shared_ptr<scene::StaticMeshActor> actor = selection_.lock();
	if (actor && (before.position != after.position || before.rotation != after.rotation || before.scale != after.scale))
	{
		recordEdit("Transform Actor", [actor, before](scene::Scene&) { actor->getTransform() = before; },
			[actor, after](scene::Scene&) { actor->getTransform() = after; }, canMergeTransform(gizmo));
	}
}


void EditorWorkspace::recordNodeTransform(const scene::ModelNodeTransformOverride& before,
	const scene::ModelNodeTransformOverride& after, bool gizmo)
{
	const std::shared_ptr<scene::StaticMeshActor> actor = selection_.lock();
	const uint32_t node = selected_node_index_;
	if (actor && (before.position != after.position || before.rotation_offset_degrees != after.rotation_offset_degrees ||
		before.scale_multiplier != after.scale_multiplier))
	{
		recordEdit("Transform Model Node", [actor, node, before](scene::Scene&) { actor->setModelNodeTransform(node, before); },
			[actor, node, after](scene::Scene&) { actor->setModelNodeTransform(node, after); }, canMergeTransform(gizmo));
	}
}


bool EditorWorkspace::canMergeTransform(bool gizmo)
{
	const std::shared_ptr<scene::StaticMeshActor> actor = selection_.lock();
	const bool merge = gesture_open_ && gesture_actor_.lock() == actor && gesture_node_ == selected_node_index_ && gesture_gizmo_ == gizmo;
	gesture_actor_ = actor;
	gesture_node_ = selected_node_index_;
	gesture_gizmo_ = gizmo;
	// The drawing scope has already popped the gizmo ID when the edit is recorded.
	gesture_open_ = gizmo ? ImGuizmo::IsUsingAny() : ImGui::IsAnyItemActive();
	return merge;
}


bool EditorWorkspace::hasUnsavedChanges() const
{
	return scene_modified_ || getEditRevision() != saved_edit_revision_;
}


uint64_t EditorWorkspace::getEditRevision() const
{
	return edit_cursor_ != 0 ? edits_[edit_cursor_ - 1].revision : 0;
}


void EditorWorkspace::applyEditHistory(scene::Scene& scene)
{
	if (undo_requested_ && edit_cursor_ != 0)
	{
		gesture_open_ = false;
		edits_[--edit_cursor_].undo(scene);
	}
	else if (redo_requested_ && edit_cursor_ < edits_.size())
	{
		gesture_open_ = false;
		edits_[edit_cursor_++].redo(scene);
	}
}


void EditorWorkspace::setActorFolder(const std::shared_ptr<scene::StaticMeshActor>& actor, size_t folder_id)
{
	if (folder_id == 0)
	{
		outliner_.actor_folders.erase(std::weak_ptr<scene::StaticMeshActor>(actor));
	}
	else
	{
		outliner_.actor_folders[actor] = folder_id;
	}
}


void EditorWorkspace::drawMenuBar(bool playing, const Levels& levels, const scene::Scene& scene, Frame& frame)
{
	add_model_requested_ = false;
	add_model_with_camera_and_light_requested_ = false;
	remove_requested_ = false;
	const bool dragging_gizmo = ImGuizmo::IsUsingAny() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
	const bool editing_text = ImGui::GetIO().WantTextInput || ImGui::IsAnyItemActive() || dragging_gizmo;
	const bool can_edit = !playing && levels.loading.empty() && !ImGui::IsPopupOpen(kLevelLoadingPopup);
	undo_requested_ = can_edit && !editing_text && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z, ImGuiInputFlags_RouteGlobal);
	redo_requested_ = can_edit && !editing_text && (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Y, ImGuiInputFlags_RouteGlobal) ||
		ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z, ImGuiInputFlags_RouteGlobal));
	bool save_requested = can_edit && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S, ImGuiInputFlags_RouteGlobal);
	bool package_level_requested = false;
	bool package_project_requested = false;
	bool open_new_level_dialog = false;
	bool open_delete_level_dialog = false;
	std::string level_to_open;
	if (!ImGui::BeginMenuBar())
	{
		return;
	}

	if (ImGui::BeginMenu("Scene", !playing))
	{
		open_new_level_dialog = ImGui::MenuItem("New Level...");
		if (ImGui::BeginMenu("Open Level", !levels.names.empty()))
		{
			for (const std::string& name : levels.names)
			{
				const bool active = name == active_scene_name_;
				if (ImGui::MenuItem(name.c_str(), nullptr, active, !active))
				{
					level_to_open = name;
				}
			}
			ImGui::EndMenu();
		}
		save_requested |= ImGui::MenuItem("Save Level", "Ctrl+S", false, !levels.active.empty());
		if (ImGui::MenuItem("Set as Startup Level", nullptr, false, !levels.active.empty() && levels.active != levels.startup))
		{
			if ((!hasUnsavedChanges() || saveActiveLevel(scene)) && setStartupLevel(settings_path_, active_scene_name_))
			{
				frame.startup_scene_name = active_scene_name_;
			}
			else
			{
				MessageBoxW(GetActiveWindow(), L"Could not set the startup level.", L"Boreal Editor", MB_OK | MB_ICONERROR);
			}
		}
		const bool can_package = level_packager_.isAvailable() && isLevelNameValid(levels.active);
		package_level_requested = ImGui::MenuItem("Package Level...", nullptr, false, can_package);
		if (!can_package && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
		{
			ImGui::SetTooltip("%s", level_packager_.isAvailable() ? "Select a level with a valid name." :
				"This project does not have Deploy packaging configured.");
		}
		package_project_requested = ImGui::MenuItem("Package Project...", nullptr, false, level_packager_.isAvailable() && !levels.names.empty());
		if (ImGui::BeginMenu("Delete Level", !levels.names.empty()))
		{
			for (const std::string& name : levels.names)
			{
				const bool eligible = name != levels.active && name != levels.startup;
				if (ImGui::MenuItem(name.c_str(), nullptr, false, eligible))
				{
					level_to_delete_ = name;
					open_delete_level_dialog = true;
				}
			}
			ImGui::Separator();
			ImGui::TextDisabled("The open and startup levels are protected.");
			ImGui::EndMenu();
		}
		ImGui::Separator();
		add_model_requested_ = ImGui::MenuItem("Add Model...");
		add_model_with_camera_and_light_requested_ = ImGui::MenuItem("Add Model with Camera and Light...");
		remove_requested_ = ImGui::MenuItem("Remove Selected", nullptr, false, !selection_.expired() && selected_node_index_ == asset::ModelNode::kNoParent);
		ImGui::EndMenu();
	}
	if (ImGui::BeginMenu("Edit", !playing))
	{
		const bool can_undo = edit_cursor_ != 0;
		const bool can_redo = edit_cursor_ < edits_.size();
		const std::string undo_label = can_undo ? std::string("Undo ") + edits_[edit_cursor_ - 1].label : "Undo";
		const std::string redo_label = can_redo ? std::string("Redo ") + edits_[edit_cursor_].label : "Redo";
		undo_requested_ |= ImGui::MenuItem(undo_label.c_str(), "Ctrl+Z", false, can_undo);
		redo_requested_ |= ImGui::MenuItem(redo_label.c_str(), "Ctrl+Y", false, can_redo);
		ImGui::EndMenu();
	}
	if (ImGui::BeginMenu("View", !playing))
	{
		if (ImGui::BeginMenu("Render Target"))
		{
			for (const render::DebugRenderViewEntry& view : render::kDebugRenderViews)
			{
				if (ImGui::MenuItem(view.label, nullptr, debug_view_ == view.mode))
				{
					debug_view_ = view.mode;
				}
			}
			ImGui::EndMenu();
		}
		ImGui::MenuItem("Isolate Selected Mesh", nullptr, &isolate_selected_mesh_, !selection_.expired() || isolate_selected_mesh_);
		ImGui::EndMenu();
	}
	if (ImGui::BeginMenu("Play"))
	{
		if (ImGui::MenuItem("Play in Viewport", nullptr, false, !playing))
		{
			frame.play_request = EPlayRequest::kPlay;
		}
		if (ImGui::MenuItem("Play Fullscreen", nullptr, false, !playing))
		{
			frame.play_request = EPlayRequest::kPlayFullscreen;
		}
		if (ImGui::MenuItem("Stop", "Esc", false, playing))
		{
			frame.play_request = EPlayRequest::kStop;
		}
		ImGui::EndMenu();
	}
	ImGui::EndMenuBar();
	if (save_requested)
	{
		saveActiveLevel(scene);
	}

	if (package_level_requested)
	{
		if (level_packager_.isRunning())
		{
			package_status_visible_ = true;
		}
		else if (hasUnsavedChanges())
		{
			ImGui::OpenPopup("Save and Package Level");
		}
		else
		{
			startPackaging(active_scene_name_);
		}
	}
	if (package_project_requested)
	{
		if (level_packager_.isRunning())
		{
			package_status_visible_ = true;
		}
		else
		{
			package_levels_.clear();
			package_startup_level_.clear();
			const std::string_view initial_level = isLevelNameValid(levels.active) ? levels.active : levels.startup;
			if (isLevelNameValid(initial_level))
			{
				package_levels_.emplace_back(initial_level);
				package_startup_level_ = initial_level;
			}
			ImGui::OpenPopup("Package Project");
		}
	}
	if (open_new_level_dialog)
	{
		new_level_name_.fill('\0');
		level_error_.clear();
		ImGui::OpenPopup("New Level");
	}
	if (open_delete_level_dialog)
	{
		level_error_.clear();
		ImGui::OpenPopup("Delete Level");
	}
	if (!level_to_open.empty())
	{
		requestOpenLevel(level_to_open, frame);
	}
}


void EditorWorkspace::drawLevelDialogs(const Levels& levels, const scene::Scene& scene, Frame& frame)
{
	constexpr ImGuiWindowFlags kDialogFlags = ImGuiWindowFlags_AlwaysAutoResize;
	std::string created_level;
	if (ImGui::BeginPopupModal("New Level", nullptr, kDialogFlags))
	{
		if (ImGui::IsWindowAppearing())
		{
			ImGui::SetKeyboardFocusHere();
		}
		ImGui::InputText("Level name", new_level_name_.data(), new_level_name_.size());
		if (!level_error_.empty())
		{
			ImGui::TextUnformatted(level_error_.c_str());
		}
		if (ImGui::Button("Cancel"))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Create"))
		{
			const std::string name(new_level_name_.data());
			if (!isLevelNameValid(name))
			{
				level_error_ = "Use letters, numbers, spaces, hyphens, or underscores.";
			}
			else if (!createLevelFile(getLevelPath(levels.data_root, name), name))
			{
				level_error_ = "Could not create the level. Check the name and project folder.";
			}
			else
			{
				created_level = name;
				frame.refresh_levels = true;
				ImGui::CloseCurrentPopup();
			}
		}
		ImGui::EndPopup();
	}
	if (!created_level.empty())
	{
		requestOpenLevel(created_level, frame);
	}

	if (ImGui::BeginPopupModal("Delete Level", nullptr, kDialogFlags))
	{
		ImGui::Text("Remove %s from the project?", level_to_delete_.c_str());
		ImGui::TextUnformatted("The level file will be renamed to .json.deleted. Its assets will remain in place.");
		if (!level_error_.empty())
		{
			ImGui::TextUnformatted(level_error_.c_str());
		}
		if (ImGui::Button("Cancel"))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::SetItemDefaultFocus();
		ImGui::SameLine();
		if (ImGui::Button("Delete"))
		{
			const std::filesystem::path path = getLevelPath(levels.data_root, level_to_delete_);
			std::filesystem::path backup = path;
			backup += ".deleted";
			std::error_code error;
			const bool eligible = level_to_delete_ != levels.active && level_to_delete_ != levels.startup;
			if (eligible && !std::filesystem::exists(backup, error) && !error)
			{
				std::filesystem::rename(path, backup, error);
				if (!error)
				{
					frame.refresh_levels = true;
					ImGui::CloseCurrentPopup();
				}
			}
			if (!frame.refresh_levels)
			{
				level_error_ = "Could not move the level file to a backup.";
			}
		}
		ImGui::EndPopup();
	}

	if (ImGui::BeginPopupModal("Unsaved level changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImGui::Text("Save changes to %s before opening %s?", active_scene_name_.c_str(), pending_scene_name_.c_str());
		if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
		{
			pending_scene_name_.clear();
			ImGui::CloseCurrentPopup();
		}
		ImGui::SetItemDefaultFocus();
		ImGui::SameLine();
		if (ImGui::Button("Save and Open") && saveActiveLevel(scene))
		{
			frame.scene_name = std::move(pending_scene_name_);
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Discard and Open"))
		{
			frame.scene_name = std::move(pending_scene_name_);
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
}


void EditorWorkspace::drawLevelLoadingWindow(const Levels& levels, std::string_view requested_scene) const
{
	const std::string_view loading = requested_scene.empty() ? levels.loading : requested_scene;
	if (!loading.empty() && !ImGui::IsPopupOpen(kLevelLoadingPopup))
	{
		ImGui::OpenPopup(kLevelLoadingPopup);
	}

	ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove;
	if (!ImGui::BeginPopupModal(kLevelLoadingPopup, nullptr, kFlags))
	{
		return;
	}

	if (!loading.empty())
	{
		ImGui::TextUnformatted("Loading level");
		ImGui::TextUnformatted(loading.data(), loading.data() + loading.size());
		ImGui::ProgressBar(-static_cast<float>(ImGui::GetTime()), ImVec2(260.0f * dpi_scale_, 0.0f), "");
	}
	else if (!levels.load_failed.empty())
	{
		ImGui::TextUnformatted("Could not load level");
		ImGui::TextUnformatted(levels.load_failed.data(), levels.load_failed.data() + levels.load_failed.size());
		if (ImGui::Button("OK"))
		{
			ImGui::CloseCurrentPopup();
		}
	}
	else
	{
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndPopup();
}


void EditorWorkspace::drawPackageDialogs(const Levels& levels, const scene::Scene& scene)
{
	if (ImGui::BeginPopupModal("Save and Package Level", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImGui::Text("Save changes to %s before building its Deploy package?", active_scene_name_.c_str());
		if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::SetItemDefaultFocus();
		ImGui::SameLine();
		if (ImGui::Button("Save and Package") && saveActiveLevel(scene))
		{
			startPackaging(active_scene_name_);
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}

	if (ImGui::BeginPopupModal("Package Project", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImGui::SeparatorText("Levels");
		const float list_width = 270.0f * dpi_scale_;
		const float list_height = 8.0f * ImGui::GetFrameHeightWithSpacing();
		ImGui::BeginChild("Package Levels", ImVec2(list_width, list_height), ImGuiChildFlags_Borders);
		for (const std::string& level : levels.names)
		{
			const bool valid = isLevelNameValid(level);
			bool selected = std::find(package_levels_.begin(), package_levels_.end(), level) != package_levels_.end();
			ImGui::BeginDisabled(!valid);
			if (ImGui::Checkbox(level.c_str(), &selected))
			{
				if (selected)
				{
					package_levels_.push_back(level);
					if (package_startup_level_.empty())
					{
						package_startup_level_ = level;
					}
				}
				else
				{
					std::erase(package_levels_, level);
					if (package_startup_level_ == level)
					{
						package_startup_level_ = package_levels_.empty() ? std::string{} : package_levels_.front();
					}
				}
			}
			ImGui::EndDisabled();
		}
		ImGui::EndChild();

		ImGui::BeginDisabled(package_levels_.empty());
		if (ImGui::BeginCombo("Startup Level", package_startup_level_.c_str()))
		{
			for (const std::string& level : package_levels_)
			{
				if (ImGui::Selectable(level.c_str(), level == package_startup_level_))
				{
					package_startup_level_ = level;
				}
			}
			ImGui::EndCombo();
		}
		ImGui::EndDisabled();

		const bool save_required = hasUnsavedChanges() &&
			std::find(package_levels_.begin(), package_levels_.end(), levels.active) != package_levels_.end();
		if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		ImGui::BeginDisabled(package_levels_.empty());
		if (ImGui::Button(save_required ? "Save and Package" : "Package") && (!save_required || saveActiveLevel(scene)))
		{
			startPackaging(package_startup_level_, package_levels_);
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndDisabled();
		ImGui::EndPopup();
	}

	if (!package_status_visible_)
	{
		return;
	}

	if (ImGui::Begin("Deploy Package", &package_status_visible_, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
	{
		ImGui::Text(packaging_project_ ? "Startup level: %s" : "Level: %s", package_level_name_.c_str());
		ImGui::TextUnformatted(level_packager_.getStatus().c_str());
		if (level_packager_.hasPackage())
		{
			if (ImGui::Button("Open Package Folder"))
			{
				level_packager_.openPackageFolder();
			}
			ImGui::SameLine();
			if (ImGui::Button("Run"))
			{
				level_packager_.runPackage();
			}
		}
		if (!level_packager_.isRunning() && level_packager_.hasLog())
		{
			if (level_packager_.hasPackage())
			{
				ImGui::SameLine();
			}
			if (ImGui::Button("Open Build Log"))
			{
				level_packager_.openLog();
			}
		}
	}
	ImGui::End();
}


void EditorWorkspace::startPackaging(const std::string& startup_level, std::span<const std::string> levels)
{
	package_level_name_ = startup_level;
	packaging_project_ = !levels.empty();
	level_packager_.start(startup_level, levels);
	package_status_visible_ = true;
}


bool EditorWorkspace::saveActiveLevel(const scene::Scene& scene)
{
	if (!saveLevel(active_level_path_, scene, outliner_))
	{
		MessageBoxW(GetActiveWindow(), L"Could not save the current level.", L"Boreal Editor", MB_OK | MB_ICONERROR);
		return false;
	}
	scene_modified_ = false;
	saved_edit_revision_ = getEditRevision();
	gesture_open_ = false;
	return true;
}


void EditorWorkspace::requestOpenLevel(const std::string& name, Frame& frame)
{
	if (hasUnsavedChanges())
	{
		pending_scene_name_ = name;
		ImGui::OpenPopup("Unsaved level changes");
	}
	else
	{
		frame.scene_name = name;
	}
}


engine::IViewportHost::EPlayRequest EditorWorkspace::drawViewportToolbar(bool playing)
{
	ImGui::AlignTextToFramePadding();
	ImGui::TextUnformatted("Viewport");

	const auto draw_button = [this](const char* id, const char* tooltip, EGizmoOperation operation)
	{
		ImGui::SameLine();
		const bool selected = gizmo_operation_ == operation;
		const ImGuiStyle& style = ImGui::GetStyle();
		ImGui::PushStyleColor(ImGuiCol_Button, style.Colors[selected ? ImGuiCol_Header : ImGuiCol_Button]);
		const float size = ImGui::GetFrameHeight();
		if (ImGui::Button(id, ImVec2(size, size)))
		{
			gizmo_operation_ = operation;
		}
		ImGui::PopStyleColor();
		ImGui::SetItemTooltip("%s", tooltip);

		ImDrawList& draw_list = *ImGui::GetWindowDrawList();
		const ImVec2 minimum = ImGui::GetItemRectMin();
		const ImVec2 center(minimum.x + size * 0.5f, minimum.y + size * 0.5f);
		const float radius = size * 0.25f;
		const float stroke = 1.4f * dpi_scale_;
		const ImU32 color = ImGui::GetColorU32(selected ? ImGuiCol_CheckMark : ImGuiCol_Text);
		if (operation == EGizmoOperation::kMove)
		{
			for (const float direction : { -1.0f, 1.0f })
			{
				const ImVec2 tip_x(center.x + radius * direction, center.y);
				const ImVec2 tip_y(center.x, center.y + radius * direction);
				const float head = radius * 0.4f;
				draw_list.AddLine(center, tip_x, color, stroke);
				draw_list.AddLine(center, tip_y, color, stroke);
				draw_list.AddLine(tip_x, ImVec2(tip_x.x - head * direction, tip_x.y - head), color, stroke);
				draw_list.AddLine(tip_x, ImVec2(tip_x.x - head * direction, tip_x.y + head), color, stroke);
				draw_list.AddLine(tip_y, ImVec2(tip_y.x - head, tip_y.y - head * direction), color, stroke);
				draw_list.AddLine(tip_y, ImVec2(tip_y.x + head, tip_y.y - head * direction), color, stroke);
			}
		}
		else if (operation == EGizmoOperation::kRotate)
		{
			draw_list.PathArcTo(center, radius, -1.57f, 3.85f);
			draw_list.PathStroke(color, 0, stroke);
			const ImVec2 tip(center.x, center.y - radius);
			draw_list.AddLine(tip, ImVec2(tip.x + radius * 0.45f, tip.y), color, stroke);
			draw_list.AddLine(ImVec2(tip.x + radius * 0.45f, tip.y), ImVec2(tip.x + radius * 0.12f, tip.y + radius * 0.38f),
				color, stroke);
		}
		else
		{
			const ImVec2 top_right(center.x + radius, center.y - radius);
			const ImVec2 bottom_left(center.x - radius, center.y + radius);
			draw_list.AddRect(ImVec2(bottom_left.x, bottom_left.y - radius * 0.65f),
				ImVec2(bottom_left.x + radius * 0.65f, bottom_left.y), color);
			draw_list.AddLine(bottom_left, top_right, color, stroke);
			draw_list.AddLine(top_right, ImVec2(top_right.x - radius * 0.7f, top_right.y), color, stroke);
			draw_list.AddLine(top_right, ImVec2(top_right.x, top_right.y + radius * 0.7f), color, stroke);
		}
	};

	ImGui::BeginDisabled(playing);
	draw_button("##Move", "Move", EGizmoOperation::kMove);
	draw_button("##Rotate", "Rotate", EGizmoOperation::kRotate);
	draw_button("##Scale", "Scale", EGizmoOperation::kScale);
	ImGui::SameLine();
	ImGui::Checkbox("Light Guides", &show_light_guides_);
	ImGui::SetItemTooltip("Show point light positions, the selected radius, and the direction of the selected sun.");
	ImGui::SameLine();
	ImGui::Checkbox("Shadow Coverage", &show_shadow_coverage_);
	ImGui::SetItemTooltip("Show the shadow map volumes used in the current frame.");
	ImGui::SameLine();
	ImGui::BeginDisabled(selection_.expired() && scene_selection_ != ESceneSelection::kPointLight);
	focus_requested_ = ImGui::Button("Focus");
	ImGui::SetItemTooltip("Frame the selected object (F).");
	ImGui::EndDisabled();
	ImGui::EndDisabled();

	ImGui::SameLine();
	if (ImGui::Button(playing ? "Stop" : "Play"))
	{
		ImGui::SetWindowFocus();
		return playing ? EPlayRequest::kStop : EPlayRequest::kPlay;
	}
	if (playing)
	{
		ImGui::SetItemTooltip("Stop play session (Esc)");
	}
	return EPlayRequest::kNone;
}


bool EditorWorkspace::drawGizmo(scene::StaticMeshActor& actor, const scene::Camera& camera)
{
	const ImVec2 image_min = ImGui::GetItemRectMin();
	const ImVec2 image_max = ImGui::GetItemRectMax();
	ImDrawList& draw_list = *ImGui::GetWindowDrawList();
	draw_list.PushClipRect(image_min, image_max, true);
	ImGuizmo::SetDrawlist(&draw_list);
	ImGuizmo::SetRect(image_min.x, image_min.y, image_max.x - image_min.x, image_max.y - image_min.y);
	ImGuizmo::PushID(&actor);

	math::Transform& transform = actor.getTransform();
	math::Transform gizmo_transform = transform;
	ImGuizmo::OPERATION operation = ImGuizmo::TRANSLATE;
	if (gizmo_operation_ == EGizmoOperation::kRotate)
	{
		operation = ImGuizmo::ROTATE;
	}
	else if (gizmo_operation_ == EGizmoOperation::kScale)
	{
		operation = ImGuizmo::SCALE;
	}

	// Edit rotation without scale, and preserve the signs of mirrored scale components.
	gizmo_transform.scale = operation == ImGuizmo::SCALE
		? math::Vector3(std::abs(transform.scale.x), std::abs(transform.scale.y), std::abs(transform.scale.z))
		: math::Vector3(1.0f, 1.0f, 1.0f);
	math::Matrix4x4 matrix = gizmo_transform.toMatrix4x4();
	static_assert(math::conventions::kMatrixLayout == math::conventions::MatrixLayout::ColumnMajor);
	const ImGuizmo::MODE mode = operation == ImGuizmo::SCALE ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
	const bool changed = ImGuizmo::Manipulate(camera.getViewMatrix().flat, camera.getProjectionMatrix().flat, operation, mode, matrix.flat);
	const bool active = ImGuizmo::IsUsing() || ImGuizmo::IsOver();
	ImGuizmo::PopID();
	draw_list.PopClipRect();

	if (changed)
	{
		const math::Transform before = transform;
		switch (gizmo_operation_)
		{
		case EGizmoOperation::kMove:
			transform.position = { matrix.at(0, 3), matrix.at(1, 3), matrix.at(2, 3) };
			break;
		case EGizmoOperation::kRotate:
		{
			const math::Vector3 rotation = translateRotationToEulerDegrees(matrix);
			transform.rotation = math::Quaternion::fromEuler(math::radians(rotation.x), math::radians(rotation.y), math::radians(rotation.z));
			break;
		}
		case EGizmoOperation::kScale:
		{
			const auto signed_scale = [&matrix](uint32_t axis, float previous_scale)
			{
				const float length = std::hypot(matrix.at(0, axis), matrix.at(1, axis), matrix.at(2, axis));
				return std::copysign(std::max(length, kMinScaleMagnitude), previous_scale);
			};
			transform.scale = { signed_scale(0, transform.scale.x), signed_scale(1, transform.scale.y), signed_scale(2, transform.scale.z) };
			break;
		}
		}
		recordActorTransform(before, transform, true);
	}

	return active;
}


bool EditorWorkspace::drawModelNodeGizmo(scene::StaticMeshActor& actor, const scene::Camera& camera)
{
	if (!actor.usesModelNodeTransforms())
	{
		return false;
	}

	const std::vector<asset::ModelNode>& nodes = actor.getModelNodes();
	const asset::ModelNode& node = nodes[selected_node_index_];
	math::Matrix4x4 parent_to_world = math::Matrix4x4::identity();
	for (uint32_t index = node.parent_index; index != asset::ModelNode::kNoParent; index = nodes[index].parent_index)
	{
		parent_to_world = nodes[index].local_transform * parent_to_world;
	}
	parent_to_world = actor.getTransform().toMatrix4x4() * parent_to_world;

	const math::Vector3 x_axis = { parent_to_world.at(0, 0), parent_to_world.at(1, 0), parent_to_world.at(2, 0) };
	const math::Vector3 y_axis = { parent_to_world.at(0, 1), parent_to_world.at(1, 1), parent_to_world.at(2, 1) };
	const math::Vector3 z_axis = { parent_to_world.at(0, 2), parent_to_world.at(1, 2), parent_to_world.at(2, 2) };
	const math::Vector3 yz_normal = y_axis.cross(z_axis);
	const float determinant = x_axis.dot(yz_normal);
	if (!std::isfinite(determinant) || determinant == 0.0f)
	{
		return false;
	}

	const math::Matrix4x4 node_to_world = parent_to_world * node.local_transform;
	const math::Vector3 world_position = { node_to_world.at(0, 3), node_to_world.at(1, 3), node_to_world.at(2, 3) };
	const scene::ModelNodeTransformOverride before = actor.getModelNodeTransform(selected_node_index_);
	const auto read_axis = [](const math::Matrix4x4& matrix, uint32_t axis)
	{
		return math::Vector3(matrix.at(0, axis), matrix.at(1, axis), matrix.at(2, axis));
	};
	const math::Vector3& scale = before.scale_multiplier;
	math::Matrix4x4 basis = math::Matrix4x4::identity();
	bool mirrored = false;
	ImGuizmo::OPERATION operation = ImGuizmo::TRANSLATE;
	if (gizmo_operation_ != EGizmoOperation::kMove)
	{
		// Build a rotation frame for ImGuizmo while the imported affine transform stays intact.
		const math::Vector3 x = read_axis(node_to_world, 0).normalize() * std::copysign(1.0f, scale.x);
		const math::Vector3 world_y = read_axis(node_to_world, 1).normalize() * std::copysign(1.0f, scale.y);
		const math::Vector3 y = (world_y - x * x.dot(world_y)).normalize();
		const math::Vector3 z = x.cross(y);
		const float handedness = z.dot(read_axis(node_to_world, 2).normalize()) * std::copysign(1.0f, scale.z);
		if (!std::isfinite(handedness) || handedness == 0.0f)
		{
			return false;
		}
		mirrored = handedness < 0.0f;
		const math::Vector3 axes[] = { x, y, z };
		for (uint32_t axis = 0; axis < 3; ++axis)
		{
			basis.at(0, axis) = axes[axis].x;
			basis.at(1, axis) = axes[axis].y;
			basis.at(2, axis) = axes[axis].z;
		}
		operation = gizmo_operation_ == EGizmoOperation::kRotate ? ImGuizmo::ROTATE : ImGuizmo::SCALE;
	}

	math::Matrix4x4 gizmo = basis;
	if (operation == ImGuizmo::SCALE)
	{
		const float magnitudes[] = { std::abs(scale.x), std::abs(scale.y), std::abs(scale.z) };
		for (uint32_t axis = 0; axis < 3; ++axis)
		{
			gizmo.at(0, axis) *= magnitudes[axis];
			gizmo.at(1, axis) *= magnitudes[axis];
			gizmo.at(2, axis) *= magnitudes[axis];
		}
	}
	gizmo.at(0, 3) = world_position.x;
	gizmo.at(1, 3) = world_position.y;
	gizmo.at(2, 3) = world_position.z;

	const ImVec2 image_min = ImGui::GetItemRectMin();
	const ImVec2 image_max = ImGui::GetItemRectMax();
	ImDrawList& draw_list = *ImGui::GetWindowDrawList();
	draw_list.PushClipRect(image_min, image_max, true);
	ImGuizmo::SetDrawlist(&draw_list);
	ImGuizmo::SetRect(image_min.x, image_min.y, image_max.x - image_min.x, image_max.y - image_min.y);
	ImGuizmo::PushID(&actor);
	ImGuizmo::PushID(static_cast<int>(selected_node_index_));
	const bool changed = ImGuizmo::Manipulate(camera.getViewMatrix().flat, camera.getProjectionMatrix().flat,
		operation, operation == ImGuizmo::TRANSLATE ? ImGuizmo::WORLD : ImGuizmo::LOCAL, gizmo.flat);
	const bool active = ImGuizmo::IsUsing() || ImGuizmo::IsOver();
	ImGuizmo::PopID();
	ImGuizmo::PopID();
	draw_list.PopClipRect();

	if (changed)
	{
		scene::ModelNodeTransformOverride after = before;
		if (operation == ImGuizmo::TRANSLATE)
		{
			// Convert the world displacement through the parent's full linear transform.
			const math::Vector3 delta = read_axis(gizmo, 3) - world_position;
			after.position = before.position + math::Vector3{
				delta.dot(yz_normal) / determinant,
				delta.dot(z_axis.cross(x_axis)) / determinant,
				delta.dot(x_axis.cross(y_axis)) / determinant
			};
		}
		else if (operation == ImGuizmo::ROTATE)
		{
			math::Matrix4x4 delta = basis.transpose() * gizmo;
			if (mirrored)
			{
				// Convert the delta from the gizmo's right-handed frame into the imported frame.
				delta.at(0, 2) *= -1.0f;
				delta.at(1, 2) *= -1.0f;
				delta.at(2, 0) *= -1.0f;
				delta.at(2, 1) *= -1.0f;
			}
			const math::Vector3& angles = before.rotation_offset_degrees;
			const math::Quaternion offset = math::Quaternion::fromEuler(math::radians(angles.x), math::radians(angles.y), math::radians(angles.z));
			after.rotation_offset_degrees = translateRotationToEulerDegrees(offset.toMatrix4x4() * delta);
		}
		else
		{
			after.scale_multiplier = {
				std::copysign(std::max(read_axis(gizmo, 0).length(), kMinScaleMagnitude), scale.x),
				std::copysign(std::max(read_axis(gizmo, 1).length(), kMinScaleMagnitude), scale.y),
				std::copysign(std::max(read_axis(gizmo, 2).length(), kMinScaleMagnitude), scale.z)
			};
		}
		if (isFinite({ after.position.x, after.position.y, after.position.z }) &&
			isFinite({ after.rotation_offset_degrees.x, after.rotation_offset_degrees.y, after.rotation_offset_degrees.z }) &&
			isFinite({ after.scale_multiplier.x, after.scale_multiplier.y, after.scale_multiplier.z }))
		{
			actor.setModelNodeTransform(selected_node_index_, after);
			recordNodeTransform(before, after, true);
		}
	}
	return active;
}


void EditorWorkspace::drawPointLightGuides(const scene::Scene& scene, const scene::Camera& camera) const
{
	const ImVec2 minimum = ImGui::GetItemRectMin();
	const ImVec2 maximum = ImGui::GetItemRectMax();
	const math::Matrix4x4& view_projection = camera.getViewProjectionMatrix();
	const auto project = [&](const math::Vector3& position, ImVec2& screen)
	{
		return projectViewportPosition(view_projection, position, minimum, maximum, screen);
	};

	ImDrawList& draw_list = *ImGui::GetWindowDrawList();
	draw_list.PushClipRect(minimum, maximum, true);
	const std::vector<scene::PointLight>& lights = scene.getPointLights();
	for (size_t index = 0; index < lights.size(); ++index)
	{
		const scene::PointLight& light = lights[index];
		const bool selected = scene_selection_ == ESceneSelection::kPointLight && selected_light_index_ == index;
		const ImU32 color = light.enabled ? IM_COL32(255, 213, 105, selected ? 255 : 180) : IM_COL32(180, 180, 180, selected ? 255 : 160);
		if (selected && light.radius > 0.0f)
		{
			constexpr int kSegments = 48;
			const math::Vector3 axes[] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
			for (int plane = 0; plane < 3; ++plane)
			{
				const math::Vector3& axis_x = axes[plane];
				const math::Vector3& axis_y = axes[(plane + 1) % 3];
				ImVec2 previous;
				bool previous_visible = project(light.position + axis_x * light.radius, previous);
				for (int segment = 1; segment <= kSegments; ++segment)
				{
					const float angle = math::constants::kTwoPi * static_cast<float>(segment) / kSegments;
					const math::Vector3 offset = (axis_x * std::cos(angle) + axis_y * std::sin(angle)) * light.radius;
					ImVec2 current;
					const bool visible = project(light.position + offset, current);
					if (visible && previous_visible)
					{
						draw_list.AddLine(previous, current, color, dpi_scale_);
					}
					previous = current;
					previous_visible = visible;
				}
			}
		}

		ImVec2 center;
		if (project(light.position, center))
		{
			const float marker_radius = (selected ? 6.0f : 4.0f) * dpi_scale_;
			draw_list.AddCircleFilled(center, marker_radius + dpi_scale_, IM_COL32(22, 22, 22, 225));
			draw_list.AddCircleFilled(center, marker_radius, color);
		}
	}
	draw_list.PopClipRect();
}


bool EditorWorkspace::drawPointLightGizmo(scene::PointLight& light, const scene::Camera& camera)
{
	const ImVec2 minimum = ImGui::GetItemRectMin();
	const ImVec2 maximum = ImGui::GetItemRectMax();
	ImDrawList& draw_list = *ImGui::GetWindowDrawList();
	draw_list.PushClipRect(minimum, maximum, true);
	ImGuizmo::SetDrawlist(&draw_list);
	ImGuizmo::SetRect(minimum.x, minimum.y, maximum.x - minimum.x, maximum.y - minimum.y);
	ImGuizmo::PushID(&light);
	math::Matrix4x4 matrix = math::Matrix4x4::identity();
	matrix.at(0, 3) = light.position.x;
	matrix.at(1, 3) = light.position.y;
	matrix.at(2, 3) = light.position.z;
	const bool changed = ImGuizmo::Manipulate(camera.getViewMatrix().flat, camera.getProjectionMatrix().flat,
		ImGuizmo::TRANSLATE, ImGuizmo::WORLD, matrix.flat);
	const bool active = ImGuizmo::IsUsing() || ImGuizmo::IsOver();
	ImGuizmo::PopID();
	draw_list.PopClipRect();

	const float position[] = { matrix.at(0, 3), matrix.at(1, 3), matrix.at(2, 3) };
	if (changed && isFinite(position))
	{
		light.position = { position[0], position[1], position[2] };
		scene_modified_ = true;
	}
	return active;
}


bool EditorWorkspace::drawDirectionalLightGuide(scene::DirectionalLight& light, const scene::Camera& camera)
{
	const ImVec2 minimum = ImGui::GetItemRectMin();
	const ImVec2 maximum = ImGui::GetItemRectMax();
	const math::Matrix4x4& view_projection = camera.getViewProjectionMatrix();
	const math::Vector3 forward = math::normalize(camera.getTarget() - camera.getPosition());
	const float margin = 48.0f * dpi_scale_;
	math::Vector3 anchor = light.shadow_center;
	ImVec2 center;
	if (!projectViewportPosition(view_projection, anchor, minimum, maximum, center) ||
		center.x < minimum.x + margin || center.x > maximum.x - margin || center.y < minimum.y + margin || center.y > maximum.y - margin)
	{
		// Keep the rotation handle accessible when the shadow center is outside the viewport.
		const float depth = std::max(3.0f, camera.getNearPlane() * 2.0f);
		anchor = camera.getPosition() + forward * depth;
		if (!projectViewportPosition(view_projection, anchor, minimum, maximum, center))
		{
			return false;
		}
	}

	const float direction_length_squared = light.direction_to_light.lengthSq();
	if (!std::isfinite(direction_length_squared) || direction_length_squared <= 0.0f)
	{
		return false;
	}
	const math::Vector3 to_light = math::normalize(light.direction_to_light);
	const math::Vector3 light_ray = -to_light;
	const ImU32 color = light.enabled ? IM_COL32(255, 213, 105, 255) : IM_COL32(180, 180, 180, 220);
	const float stroke = 1.5f * dpi_scale_;
	ImDrawList& draw_list = *ImGui::GetWindowDrawList();
	draw_list.PushClipRect(minimum, maximum, true);
	draw_list.AddCircle(center, 8.0f * dpi_scale_, color, 0, stroke);
	for (int index = 0; index < 8; ++index)
	{
		const float angle = static_cast<float>(index) * math::constants::kTwoPi / 8.0f;
		const float x = std::cos(angle) * dpi_scale_;
		const float y = std::sin(angle) * dpi_scale_;
		draw_list.AddLine({ center.x + 11.0f * x, center.y + 11.0f * y },
			{ center.x + 15.0f * x, center.y + 15.0f * y }, color, stroke);
	}

	const float ray_step = (anchor - camera.getPosition()).dot(forward) * 0.1f;
	ImVec2 projected_ray;
	if (projectViewportPosition(view_projection, anchor + light_ray * ray_step, minimum, maximum, projected_ray))
	{
		const float dx = projected_ray.x - center.x;
		const float dy = projected_ray.y - center.y;
		const float screen_length = std::hypot(dx, dy);
		if (screen_length > 0.5f)
		{
			const float x = dpi_scale_ * dx / screen_length;
			const float y = dpi_scale_ * dy / screen_length;
			for (const float offset : { -11.0f, 0.0f, 11.0f })
			{
				const ImVec2 start(center.x + x * 19.0f - y * offset, center.y + y * 19.0f + x * offset);
				const ImVec2 tip(start.x + x * 35.0f, start.y + y * 35.0f);
				draw_list.AddLine(start, tip, color, stroke);
				draw_list.AddLine(tip, { tip.x - x * 8.0f - y * 4.0f, tip.y - y * 8.0f + x * 4.0f }, color, stroke);
				draw_list.AddLine(tip, { tip.x - x * 8.0f + y * 4.0f, tip.y - y * 8.0f - x * 4.0f }, color, stroke);
			}
		}
	}

	bool active = false;
	if (!camera_active_ && gizmo_operation_ == EGizmoOperation::kRotate)
	{
		const math::Vector3 axis = std::abs(to_light.y) < 0.99f ? math::Vector3(0.0f, 1.0f, 0.0f) : math::Vector3(1.0f, 0.0f, 0.0f);
		const math::Vector3 right = math::normalize(axis.cross(to_light));
		const math::Vector3 up = to_light.cross(right);
		math::Matrix4x4 matrix = {
			right.x, up.x, to_light.x, anchor.x,
			right.y, up.y, to_light.y, anchor.y,
			right.z, up.z, to_light.z, anchor.z,
			0.0f,    0.0f, 0.0f,       1.0f
		};
		ImGuizmo::SetDrawlist(&draw_list);
		ImGuizmo::SetRect(minimum.x, minimum.y, maximum.x - minimum.x, maximum.y - minimum.y);
		ImGuizmo::PushID(&light);
		const bool changed = ImGuizmo::Manipulate(camera.getViewMatrix().flat, camera.getProjectionMatrix().flat,
			ImGuizmo::ROTATE, ImGuizmo::WORLD, matrix.flat);
		active = ImGuizmo::IsUsing() || ImGuizmo::IsOver();
		ImGuizmo::PopID();
		const float direction[] = { matrix.at(0, 2), matrix.at(1, 2), matrix.at(2, 2) };
		if (changed && isFinite(direction))
		{
			light.direction_to_light = math::normalize(math::Vector3(direction[0], direction[1], direction[2]));
			scene_modified_ = true;
		}
	}
	draw_list.PopClipRect();
	return active;
}


std::shared_ptr<scene::StaticMeshActor> EditorWorkspace::drawOutliner(scene::Scene& scene)
{
	ImGui::SeparatorText("Outliner");
	ImGui::SetNextItemWidth(-1.0f);
	ImGui::InputTextWithHint("##outliner_search", "Search Outliner", outliner_search_.data(), outliner_search_.size());
	const bool searching = outliner_search_[0] != '\0';
	const std::vector<std::shared_ptr<scene::StaticMeshActor>>& actors = scene.getStaticMeshActors();
	std::shared_ptr<scene::StaticMeshActor> selected_actor = selection_.lock();
	if (std::find(actors.begin(), actors.end(), selected_actor) == actors.end())
	{
		selected_actor.reset();
		selection_.reset();
		selected_node_index_ = asset::ModelNode::kNoParent;
	}

	if (ImGui::Button("Add Model...") || add_model_requested_ || add_model_with_camera_and_light_requested_)
	{
		const std::filesystem::path path = browseModelFile();
		if (!path.empty())
		{
			const std::string filename = utility::translateWStringToString(path.filename().wstring());
			const scene::Camera previous_camera = scene.getCamera();
			const scene::DirectionalLight previous_light = scene.getDirectionalLight();
			const scene::EModelImportMode mode = add_model_with_camera_and_light_requested_
				? scene::EModelImportMode::kIncludeCameraAndLight : scene::EModelImportMode::kModelOnly;
			scene::ModelImportResult imported = scene::SceneLoader::addModel(scene,
				utility::translateWStringToString(path.wstring()), utility::translateWStringToString(path.stem().wstring()), mode);
			if (imported.actor)
			{
				selected_actor = std::move(imported.actor);
				selectActor(selected_actor);
				model_error_.clear();
				const size_t index = actors.size() - 1;
				gesture_open_ = false;
				const scene::Camera imported_camera = scene.getCamera();
				const scene::DirectionalLight imported_light = scene.getDirectionalLight();
				const bool has_camera = imported.imported_camera;
				const bool has_light = imported.imported_directional_light;
				recordEdit("Add Model",
					[selected_actor, previous_camera, previous_light, has_camera, has_light](scene::Scene& target)
					{
						target.removeActor(selected_actor);
						if (has_camera)
						{
							target.getCamera() = previous_camera;
						}
						if (has_light)
						{
							target.getDirectionalLight() = previous_light;
						}
					},
					[selected_actor, index, imported_camera, imported_light, has_camera, has_light](scene::Scene& target)
					{
						target.insertStaticMeshActor(selected_actor, index);
						if (has_camera)
						{
							target.getCamera() = imported_camera;
						}
						if (has_light)
						{
							target.getDirectionalLight() = imported_light;
						}
					});
			}
			else
			{
				model_error_ = "Could not load model: " + filename;
			}
		}
	}

	ImGui::SameLine();
	const bool can_remove = selected_actor && selected_node_index_ == asset::ModelNode::kNoParent;
	ImGui::BeginDisabled(!can_remove);
	if ((ImGui::Button("Remove") || remove_requested_) && can_remove)
	{
		const auto actor_position = std::find(actors.begin(), actors.end(), selected_actor);
		const size_t index = static_cast<size_t>(actor_position - actors.begin());
		const auto folder = outliner_.actor_folders.find(selected_actor);
		const size_t folder_id = folder == outliner_.actor_folders.end() ? 0 : folder->second;
		setActorFolder(selected_actor, 0);
		scene.removeActor(selected_actor);
		gesture_open_ = false;
		recordEdit("Remove Model", [this, selected_actor, index, folder_id](scene::Scene& target)
		{
			target.insertStaticMeshActor(selected_actor, index);
			setActorFolder(selected_actor, folder_id);
		}, [this, selected_actor](scene::Scene& target)
		{
			setActorFolder(selected_actor, 0);
			target.removeActor(selected_actor);
		});
		selection_.reset();
		selected_node_index_ = asset::ModelNode::kNoParent;
		selected_actor.reset();
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::Button("New Folder"))
	{
		requestFolderDialog(0, false);
	}
	if (!model_error_.empty())
	{
		ImGui::TextWrapped("%s", model_error_.c_str());
	}

	ImGui::Separator();
	ImGui::PushID(active_scene_name_.c_str());
	ImGui::PushID(searching ? 1 : 0);
	ImGuiTreeNodeFlags level_flags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
	if (scene_selection_ == ESceneSelection::kLevel)
	{
		level_flags |= ImGuiTreeNodeFlags_Selected;
	}
	if (searching || reveal_selection_)
	{
		ImGui::SetNextItemOpen(true, ImGuiCond_Always);
	}
	const bool level_open = ImGui::TreeNodeEx("##level", level_flags, "%s", scene.getName().c_str());
	if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
	{
		selection_.reset();
		selected_node_index_ = asset::ModelNode::kNoParent;
		scene_selection_ = ESceneSelection::kLevel;
	}
	if (!level_open)
	{
		drawFolderDialog();
		ImGui::PopID();
		ImGui::PopID();
		return selection_.lock();
	}

	drawLightingFolder(scene);
	if (matchesOutlinerSearch("Camera", outliner_search_.data()))
	{
		drawSceneItem("Camera", ESceneSelection::kCamera);
	}
	if (searching || reveal_selection_)
	{
		ImGui::SetNextItemOpen(true, ImGuiCond_Always);
	}
	const bool models_open = ImGui::TreeNodeEx("Models", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth);
	acceptActorDrop(0);
	if (models_open)
	{
		drawModelFolder(actors, 0, matchesOutlinerSearch("Models", outliner_search_.data()));

		ImGui::TreePop();
	}
	ImGui::TreePop();
	if (moved_actor_)
	{
		const auto actor = std::find_if(actors.begin(), actors.end(), [this](const std::shared_ptr<scene::StaticMeshActor>& candidate)
		{
			return candidate.get() == moved_actor_;
		});
		if (actor != actors.end())
		{
			const auto folder = outliner_.actor_folders.find(*actor);
			const size_t previous_folder_id = folder == outliner_.actor_folders.end() ? 0 : folder->second;
			if (previous_folder_id != drop_folder_id_)
			{
				const std::shared_ptr<scene::StaticMeshActor>& moved = *actor;
				const size_t destination = drop_folder_id_;
				setActorFolder(moved, destination);
				gesture_open_ = false;
				recordEdit("Move Model to Folder", [this, moved, previous_folder_id](scene::Scene&) { setActorFolder(moved, previous_folder_id); },
					[this, moved, destination](scene::Scene&) { setActorFolder(moved, destination); });
			}
		}
		moved_actor_ = nullptr;
	}
	drawFolderDialog();
	ImGui::PopID();
	ImGui::PopID();
	return selection_.lock();
}


void EditorWorkspace::focusSelection(const scene::Scene& scene, scene::Camera& camera) const
{
	math::AABB bounds;
	const std::shared_ptr<scene::StaticMeshActor> actor = selection_.lock();
	if (actor)
	{
		const math::Matrix4x4 actor_world = actor->getTransform().toMatrix4x4();
		for (const scene::MeshSlot& slot : actor->getMeshRenderer().getMeshSlots())
		{
			if (!slot.local_bounds.isValid() || !actor->isSlotInModelSubtree(slot, selected_node_index_))
			{
				continue;
			}

			const math::Matrix4x4 world = actor_world * slot.local_transform;
			for (uint32_t corner = 0; corner < 8; ++corner)
			{
				const math::Vector4 local(
					(corner & 1) ? slot.local_bounds.max.x : slot.local_bounds.min.x,
					(corner & 2) ? slot.local_bounds.max.y : slot.local_bounds.min.y,
					(corner & 4) ? slot.local_bounds.max.z : slot.local_bounds.min.z, 1.0f);
				const math::Vector4 point = world * local;
				bounds.expand({ point.x, point.y, point.z });
			}
		}
		if (!bounds.isValid() && selected_node_index_ == asset::ModelNode::kNoParent)
		{
			const math::Vector3& pivot = actor->getTransform().position;
			bounds = math::AABB::fromCenterExtent(pivot, { 0.25f, 0.25f, 0.25f });
		}
	}
	else if (scene_selection_ == ESceneSelection::kPointLight && selected_light_index_ < scene.getPointLights().size())
	{
		const scene::PointLight& light = scene.getPointLights()[selected_light_index_];
		const float radius = std::max(light.radius, 0.1f);
		bounds = math::AABB::fromCenterExtent(light.position, { radius, radius, radius });
	}

	if (bounds.isValid())
	{
		const math::Vector3 forward = math::normalize(camera.getTarget() - camera.getPosition());
		const float vertical_half_fov = camera.getFovY() * 0.5f;
		const float horizontal_half_fov = std::atan(std::tan(vertical_half_fov) * camera.getAspect());
		const float radius = actor ? std::max(bounds.extent().length(), 0.1f) : std::max(bounds.extent().x, 0.1f);
		const float distance = std::max(radius * 1.1f / std::sin(std::min(vertical_half_fov, horizontal_half_fov)),
			radius + camera.getNearPlane());
		const math::Vector3 center = bounds.center();
		if (std::isfinite(distance))
		{
			camera.setLookAt(center - forward * distance, center, camera.getUp());
		}
	}
}


void EditorWorkspace::drawLightingFolder(scene::Scene& scene)
{
	const std::string_view query(outliner_search_.data());
	const bool show_all = matchesOutlinerSearch("Lighting", query);
	const bool show_directional = show_all || matchesOutlinerSearch("Directional Light", query);
	const bool show_sky = show_all || matchesOutlinerSearch("Sky Environment", query);
	std::vector<scene::PointLight>& lights = scene.getPointLights();
	std::vector<size_t> visible_lights;
	for (size_t index = 0; index < lights.size(); ++index)
	{
		const std::string label = "Point Light " + std::to_string(index + 1);
		if (show_all || matchesOutlinerSearch(label, query))
		{
			visible_lights.push_back(index);
		}
	}
	if (!show_all && !show_directional && !show_sky && visible_lights.empty())
	{
		return;
	}
	if (!query.empty())
	{
		ImGui::SetNextItemOpen(true, ImGuiCond_Always);
	}
	if (!ImGui::TreeNodeEx("Lighting", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth))
	{
		return;
	}

	if (show_directional)
	{
		drawSceneItem("Directional Light", ESceneSelection::kDirectionalLight);
	}
	if (show_sky)
	{
		drawSceneItem("Sky Environment", ESceneSelection::kEnvironment);
	}
	for (const size_t index : visible_lights)
	{
		const std::string label = "Point Light " + std::to_string(index + 1);
		drawSceneItem(label.c_str(), ESceneSelection::kPointLight, index);
	}
	ImGui::BeginDisabled(lights.size() >= scene::kMaxPointLights);
	if (ImGui::SmallButton("Add Point Light"))
	{
		const scene::Camera& camera = scene.getCamera();
		const math::Vector3 forward = math::normalize(camera.getTarget() - camera.getPosition());
		lights.emplace_back().position = camera.getPosition() + forward * 2.0f;
		gizmo_operation_ = EGizmoOperation::kMove;
		selection_.reset();
		selected_node_index_ = asset::ModelNode::kNoParent;
		scene_selection_ = ESceneSelection::kPointLight;
		selected_light_index_ = lights.size() - 1;
		scene_modified_ = true;
	}
	ImGui::EndDisabled();
	ImGui::TreePop();
}


void EditorWorkspace::drawSceneItem(const char* label, ESceneSelection kind, size_t index)
{
	constexpr ImGuiTreeNodeFlags kLeafFlags = ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
	const bool selected = scene_selection_ == kind && (kind != ESceneSelection::kPointLight || selected_light_index_ == index);
	ImGui::TreeNodeEx(label, selected ? kLeafFlags | ImGuiTreeNodeFlags_Selected : kLeafFlags);
	if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
	{
		selection_.reset();
		selected_node_index_ = asset::ModelNode::kNoParent;
		scene_selection_ = kind;
		selected_light_index_ = index;
		if (kind == ESceneSelection::kDirectionalLight)
		{
			gizmo_operation_ = EGizmoOperation::kRotate;
		}
		else if (kind == ESceneSelection::kPointLight)
		{
			gizmo_operation_ = EGizmoOperation::kMove;
		}
	}
}


void EditorWorkspace::drawModelFolder(const std::vector<std::shared_ptr<scene::StaticMeshActor>>& actors, size_t folder_id, bool show_all)
{
	const std::string_view query(outliner_search_.data());
	for (size_t index = 0; index < outliner_.folders.size(); ++index)
	{
		const OutlinerFolder& folder = outliner_.folders[index];
		if (folder.parent != folder_id)
		{
			continue;
		}
		const size_t child_id = index + 1;
		ImGui::PushID(static_cast<int>(child_id));
		bool reveal_folder = false;
		if (reveal_selection_)
		{
			const auto selected_folder = outliner_.actor_folders.find(selection_);
			size_t ancestor = selected_folder == outliner_.actor_folders.end() ? 0 : selected_folder->second;
			while (ancestor != 0 && ancestor != child_id)
			{
				ancestor = outliner_.folders[ancestor - 1].parent;
			}
			reveal_folder = ancestor == child_id;
		}
		if (!query.empty() || reveal_folder)
		{
			ImGui::SetNextItemOpen(true, ImGuiCond_Always);
		}
		const bool open = ImGui::TreeNodeEx("##folder", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", folder.label.c_str());
		acceptActorDrop(child_id);
		if (ImGui::BeginPopupContextItem("Folder actions"))
		{
			if (ImGui::MenuItem("New Subfolder..."))
			{
				requestFolderDialog(child_id, false);
			}
			if (ImGui::MenuItem("Rename..."))
			{
				requestFolderDialog(child_id, true);
			}
			ImGui::EndPopup();
		}
		if (open)
		{
			drawModelFolder(actors, child_id, show_all || matchesOutlinerSearch(folder.label, query));
			ImGui::TreePop();
		}
		ImGui::PopID();
	}

	for (const std::shared_ptr<scene::StaticMeshActor>& actor : actors)
	{
		const auto folder = outliner_.actor_folders.find(actor);
		const size_t actor_folder = folder == outliner_.actor_folders.end() ? 0 : folder->second;
		if (actor_folder == folder_id)
		{
			if (show_all || matchesOutlinerSearch(actor->getName(), query))
			{
				drawOutlinerActor(actor, {});
			}
			else
			{
				const std::vector<uint8_t> visible = filterModelNodes(*actor, query);
				if (std::find(visible.begin(), visible.end(), 1) != visible.end())
				{
					drawOutlinerActor(actor, visible);
				}
			}
		}
	}
}


void EditorWorkspace::drawOutlinerActor(const std::shared_ptr<scene::StaticMeshActor>& actor, std::span<const uint8_t> visible_nodes)
{
	ImGui::PushID(actor.get());
	const std::vector<asset::ModelNode>& nodes = actor->getModelNodes();
	ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
	if (nodes.empty())
	{
		flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
	}
	if (actor == selection_.lock() && selected_node_index_ == asset::ModelNode::kNoParent)
	{
		flags |= ImGuiTreeNodeFlags_Selected;
	}
	const bool reveal_actor = reveal_selection_ && actor == selection_.lock();
	if ((outliner_search_[0] != '\0' || reveal_actor) && !nodes.empty())
	{
		ImGui::SetNextItemOpen(true, ImGuiCond_Always);
	}
	const bool open = ImGui::TreeNodeEx("##actor", flags, "%s", actor->getName().c_str());
	if (reveal_actor && selected_node_index_ == asset::ModelNode::kNoParent)
	{
		ImGui::SetScrollHereY();
		reveal_selection_ = false;
	}
	if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
	{
		selectActor(actor);
	}
	if (ImGui::BeginDragDropSource())
	{
		const scene::StaticMeshActor* source = actor.get();
		ImGui::SetDragDropPayload("BOREAL_OUTLINER_ACTOR", &source, sizeof(source), ImGuiCond_Once);
		ImGui::TextUnformatted(actor->getName().c_str());
		ImGui::EndDragDropSource();
	}
	if (ImGui::BeginPopupContextItem("Actor actions"))
	{
		if (ImGui::BeginMenu("Move to Folder"))
		{
			if (ImGui::MenuItem("Models"))
			{
				moved_actor_ = actor.get();
				drop_folder_id_ = 0;
			}
			for (size_t index = 0; index < outliner_.folders.size(); ++index)
			{
				const OutlinerFolder& folder = outliner_.folders[index];
				std::string path = folder.label;
				for (size_t parent = folder.parent; parent != 0; parent = outliner_.folders[parent - 1].parent)
				{
					path = outliner_.folders[parent - 1].label + " / " + path;
				}
				ImGui::PushID(static_cast<int>(index));
				if (ImGui::MenuItem(path.c_str()))
				{
					moved_actor_ = actor.get();
					drop_folder_id_ = index + 1;
				}
				ImGui::PopID();
			}
			ImGui::EndMenu();
		}
		ImGui::EndPopup();
	}
	if (open && !nodes.empty())
	{
		for (uint32_t node_index = 0; node_index < nodes.size(); ++node_index)
		{
			if (nodes[node_index].parent_index == asset::ModelNode::kNoParent)
			{
				drawModelNode(actor, node_index, visible_nodes);
			}
		}
		ImGui::TreePop();
	}
	ImGui::PopID();
}


void EditorWorkspace::acceptActorDrop(size_t folder_id)
{
	if (ImGui::BeginDragDropTarget())
	{
		const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("BOREAL_OUTLINER_ACTOR");
		if (payload && payload->IsDelivery() && payload->DataSize == static_cast<int>(sizeof(moved_actor_)))
		{
			std::memcpy(&moved_actor_, payload->Data, sizeof(moved_actor_));
			drop_folder_id_ = folder_id;
		}
		ImGui::EndDragDropTarget();
	}
}


void EditorWorkspace::requestFolderDialog(size_t folder_id, bool rename)
{
	folder_name_.fill('\0');
	if (rename)
	{
		const std::string& label = outliner_.folders[folder_id - 1].label;
		std::copy_n(label.begin(), std::min(label.size(), folder_name_.size() - 1), folder_name_.begin());
	}
	dialog_folder_id_ = folder_id;
	rename_folder_ = rename;
	folder_dialog_requested_ = true;
}


void EditorWorkspace::drawFolderDialog()
{
	if (folder_dialog_requested_)
	{
		ImGui::OpenPopup("Folder");
		folder_dialog_requested_ = false;
	}
	if (!ImGui::BeginPopupModal("Folder", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		return;
	}

	ImGui::InputText("Name", folder_name_.data(), folder_name_.size());
	const std::string label(folder_name_.data());
	const size_t parent_id = rename_folder_ ? outliner_.folders[dialog_folder_id_ - 1].parent : dialog_folder_id_;
	const bool duplicate = std::any_of(outliner_.folders.begin(), outliner_.folders.end(), [&](const OutlinerFolder& folder)
	{
		return folder.parent == parent_id && folder.label == label &&
			(!rename_folder_ || &folder != &outliner_.folders[dialog_folder_id_ - 1]);
	});
	ImGui::BeginDisabled(duplicate || label.find_first_not_of(" \t") == std::string::npos);
	if (ImGui::Button(rename_folder_ ? "Rename" : "Create"))
	{
		if (rename_folder_)
		{
			outliner_.folders[dialog_folder_id_ - 1].label = label;
		}
		else
		{
			outliner_.folders.push_back({ label, parent_id });
		}
		scene_modified_ = true;
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::Button("Cancel"))
	{
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndPopup();
}


void EditorWorkspace::drawModelNode(const std::shared_ptr<scene::StaticMeshActor>& actor, uint32_t node_index,
	std::span<const uint8_t> visible_nodes)
{
	if (!visible_nodes.empty() && !visible_nodes[node_index])
	{
		return;
	}
	const asset::ModelNode& node = actor->getModelNodes()[node_index];
	ImGui::PushID(static_cast<int>(node_index));
	ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
	if (node.children.empty())
	{
		flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
	}
	if (node_index == selected_node_index_ && actor == selection_.lock())
	{
		flags |= ImGuiTreeNodeFlags_Selected;
	}
	const bool reveal_node = reveal_selection_ && actor == selection_.lock();
	uint32_t ancestor = reveal_node ? selected_node_index_ : asset::ModelNode::kNoParent;
	while (ancestor < actor->getModelNodes().size() && ancestor != node_index)
	{
		ancestor = actor->getModelNodes()[ancestor].parent_index;
	}
	if ((outliner_search_[0] != '\0' || ancestor == node_index) && !node.children.empty())
	{
		ImGui::SetNextItemOpen(true, ImGuiCond_Always);
	}
	const bool open = ImGui::TreeNodeEx("##node", flags, "%s", node.name.empty() ? "Unnamed node" : node.name.c_str());
	if (reveal_node && selected_node_index_ == node_index)
	{
		ImGui::SetScrollHereY();
		reveal_selection_ = false;
	}
	if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
	{
		selection_ = actor;
		scene_selection_ = ESceneSelection::kNone;
		selected_node_index_ = node_index;
	}
	if (open && !node.children.empty())
	{
		for (const uint32_t child_index : node.children)
		{
			drawModelNode(actor, child_index, visible_nodes);
		}
		ImGui::TreePop();
	}
	ImGui::PopID();
}


void EditorWorkspace::selectActor(const std::shared_ptr<scene::StaticMeshActor>& actor)
{
	selection_ = actor;
	scene_selection_ = ESceneSelection::kNone;
	selected_node_index_ = asset::ModelNode::kNoParent;
	displayed_rotation_ = actor->getTransform().rotation;
	rotation_degrees_ = translateRotationToEulerDegrees(displayed_rotation_.toMatrix4x4());
}


void EditorWorkspace::drawDetails(scene::StaticMeshActor& actor)
{
	if (selected_node_index_ != asset::ModelNode::kNoParent)
	{
		const asset::ModelNode& node = actor.getModelNodes()[selected_node_index_];
		ImGui::TextUnformatted(node.name.empty() ? "Unnamed node" : node.name.c_str());
		ImGui::Text("Meshes: %zu", node.mesh_indices.size());
		const scene::ModelNodeTransformOverride before = actor.getModelNodeTransform(selected_node_index_);
		scene::ModelNodeTransformOverride transform = before;
		float position[] = { transform.position.x, transform.position.y, transform.position.z };
		const math::Vector3& rotation_offset = transform.rotation_offset_degrees;
		float rotation[] = { rotation_offset.x, rotation_offset.y, rotation_offset.z };
		float scale[] = { transform.scale_multiplier.x, transform.scale_multiplier.y, transform.scale_multiplier.z };
		bool changed = false;
		ImGui::BeginDisabled(!actor.usesModelNodeTransforms());
		if (ImGui::DragFloat3("Local position", position, 0.01f, 0.0f, 0.0f, "%.3f") && isFinite(position))
		{
			transform.position = { position[0], position[1], position[2] };
			changed = true;
		}
		if (ImGui::DragFloat3("Rotation offset (deg)", rotation, 0.5f, 0.0f, 0.0f, "%.1f") && isFinite(rotation))
		{
			transform.rotation_offset_degrees = { rotation[0], rotation[1], rotation[2] };
			changed = true;
		}
		if (ImGui::DragFloat3("Scale multiplier", scale, 0.01f, 0.0f, 0.0f, "%.3f") && isFinite(scale))
		{
			for (float& axis : scale)
			{
				axis = std::copysign(std::max(std::abs(axis), kMinScaleMagnitude), axis);
			}
			transform.scale_multiplier = { scale[0], scale[1], scale[2] };
			changed = true;
		}
		ImGui::EndDisabled();
		if (changed)
		{
			actor.setModelNodeTransform(selected_node_index_, transform);
			recordNodeTransform(before, transform, false);
		}
		ImGui::SeparatorText("Local transform");
		for (uint32_t row = 0; row < 4; ++row)
		{
			const math::Matrix4x4& matrix = node.local_transform;
			ImGui::Text("%8.3f %8.3f %8.3f %8.3f", matrix[row][0], matrix[row][1], matrix[row][2], matrix[row][3]);
		}
		return;
	}

	ImGui::PushID(&actor);
	ImGui::TextUnformatted(actor.getName().c_str());
	ImGui::SeparatorText("Transform");
	math::Transform& transform = actor.getTransform();
	if (transform.rotation != displayed_rotation_)
	{
		rotation_degrees_ = translateRotationToEulerDegrees(transform.rotation.toMatrix4x4());
		displayed_rotation_ = transform.rotation;
	}

	if (!ImGui::BeginTable("Transform properties", 4, ImGuiTableFlags_SizingStretchProp))
	{
		ImGui::PopID();
		return;
	}
	ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 1.5f);
	ImGui::TableSetupColumn("X", ImGuiTableColumnFlags_WidthStretch, 1.0f);
	ImGui::TableSetupColumn("Y", ImGuiTableColumnFlags_WidthStretch, 1.0f);
	ImGui::TableSetupColumn("Z", ImGuiTableColumnFlags_WidthStretch, 1.0f);
	ImGui::TableHeadersRow();

	const math::Transform before = transform;
	float position[] = { transform.position.x, transform.position.y, transform.position.z };
	if (drawTransformRow("Position", position, "%.3f") && isFinite(position))
	{
		transform.position = { position[0], position[1], position[2] };
	}

	float rotation[] = { rotation_degrees_.x, rotation_degrees_.y, rotation_degrees_.z };
	if (drawTransformRow("Rotation (deg)", rotation, "%.1f") && isFinite(rotation))
	{
		rotation_degrees_ = { rotation[0], rotation[1], rotation[2] };
		transform.rotation = math::Quaternion::fromEuler(math::radians(rotation[0]), math::radians(rotation[1]), math::radians(rotation[2]));
		displayed_rotation_ = transform.rotation;
	}

	float scale[] = { transform.scale.x, transform.scale.y, transform.scale.z };
	if (drawTransformRow("Scale", scale, "%.3f") && isFinite(scale))
	{
		for (float& axis : scale)
		{
			axis = std::copysign(std::max(std::abs(axis), kMinScaleMagnitude), axis);
		}
		transform.scale = { scale[0], scale[1], scale[2] };
	}
	ImGui::EndTable();
	ImGui::PopID();
	recordActorTransform(before, transform, false);
}

void EditorWorkspace::drawSceneDetails(scene::Scene& scene)
{
	ImGui::PushID(static_cast<int>(scene_selection_));
	switch (scene_selection_)
	{
	case ESceneSelection::kLevel:
	{
		ImGui::TextUnformatted(scene.getName().c_str());
		float exposure = scene.getExposureEv();
		if (ImGui::SliderFloat("Exposure (EV)", &exposure, scene::kMinExposureEv, scene::kMaxExposureEv))
		{
			scene.setExposureEv(exposure);
			scene_modified_ = true;
		}
		break;
	}
	case ESceneSelection::kDirectionalLight:
	{
		ImGui::TextUnformatted("Directional Light");
		scene::DirectionalLight& light = scene.getDirectionalLight();
		scene_modified_ |= ImGui::Checkbox("Enabled", &light.enabled);
		math::Vector3 direction = light.direction_to_light;
		if (drawVectorControl("Direction to light", direction, 0.01f) && direction.dot(direction) > 0.000001f)
		{
			light.direction_to_light = direction;
			scene_modified_ = true;
		}
		scene_modified_ |= ImGui::Checkbox("Use lux", &light.use_lux);
		if (light.use_lux)
		{
			scene_modified_ |= ImGui::DragFloat("Illuminance (lx)", &light.intensity, 1.0f, 0.0f);
			light.intensity = std::max(light.intensity, 0.0f);
		}
		else
		{
			scene_modified_ |= ImGui::DragFloat("Intensity", &light.intensity, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		}
		float color[] = { light.color.x, light.color.y, light.color.z };
		if (ImGui::ColorEdit3("Color", color) && isFinite(color))
		{
			light.color = { color[0], color[1], color[2] };
			scene_modified_ = true;
		}
		break;
	}
	case ESceneSelection::kPointLight:
	{
		std::vector<scene::PointLight>& lights = scene.getPointLights();
		if (selected_light_index_ >= lights.size())
		{
			scene_selection_ = ESceneSelection::kNone;
			break;
		}
		ImGui::Text("Point Light %zu", selected_light_index_ + 1);
		scene::PointLight& light = lights[selected_light_index_];
		scene_modified_ |= ImGui::Checkbox("Enabled", &light.enabled);
		scene_modified_ |= drawVectorControl("Position", light.position, 0.05f);
		scene_modified_ |= ImGui::DragFloat("Intensity", &light.intensity, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		scene_modified_ |= ImGui::DragFloat("Radius", &light.radius, 0.05f, 0.01f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		float color[] = { light.color.x, light.color.y, light.color.z };
		if (ImGui::ColorEdit3("Color", color) && isFinite(color))
		{
			light.color = { color[0], color[1], color[2] };
			scene_modified_ = true;
		}
		if (ImGui::Button("Remove Point Light"))
		{
			lights.erase(lights.begin() + static_cast<std::ptrdiff_t>(selected_light_index_));
			scene_selection_ = ESceneSelection::kNone;
			scene_modified_ = true;
		}
		break;
	}
	case ESceneSelection::kEnvironment:
	{
		ImGui::TextUnformatted("Sky Environment");
		const std::string& path = scene.getEnvironmentPath();
		ImGui::TextWrapped("%s", path.empty() ? "No environment texture" : path.c_str());
		bool follow_light = scene.usesDirectionalSkySun();
		if (ImGui::Checkbox("Follow directional light", &follow_light))
		{
			scene.setDirectionalSkySun(follow_light);
			scene_modified_ = true;
		}
		break;
	}
	case ESceneSelection::kCamera:
	{
		const scene::Camera& camera = scene.getCamera();
		const math::Vector3& position = camera.getPosition();
		ImGui::TextUnformatted("Camera");
		ImGui::Text("Position: %.2f, %.2f, %.2f", position.x, position.y, position.z);
		ImGui::Text("Vertical FOV: %.1f deg", math::degrees(camera.getFovY()));
		break;
	}
	case ESceneSelection::kNone:
		break;
	}
	ImGui::PopID();
}

} // namespace editor
