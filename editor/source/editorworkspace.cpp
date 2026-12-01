#include "editorworkspace.h"

#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>
#include <engine/math/math_utils.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>

#include <imgui.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <vector>

#include <windows.h>
#include <commdlg.h>


namespace editor
{
namespace {

constexpr float kSplitterWidth = 10.0f;
constexpr float kFontSize = 17.0f;
constexpr float kMinScaleMagnitude = 0.001f;


bool isFinite(const float (&values)[3])
{
	return std::isfinite(values[0]) && std::isfinite(values[1]) && std::isfinite(values[2]);
}


math::Vector3 translateRotationToEulerDegrees(const math::Matrix4x4& matrix)
{
	const float cos_y = std::hypot(matrix.at(0, 0), matrix.at(1, 0));
	const float y = std::atan2(-matrix.at(2, 0), cos_y);
	if (cos_y <= 0.000001f)
	{
		// At gimbal lock, assign the combined X/Z rotation to Z.
		return { 0.0f, math::degrees(y), math::degrees(std::atan2(-matrix.at(0, 1), matrix.at(1, 1))) };
	}

	return {
		math::degrees(std::atan2(matrix.at(2, 1), matrix.at(2, 2))),
		math::degrees(y),
		math::degrees(std::atan2(matrix.at(1, 0), matrix.at(0, 0)))
	};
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
}


engine::IViewportHost::Size EditorWorkspace::beginViewport()
{
	ImGuizmo::BeginFrame();
	const ImGuiViewport& main_viewport = *ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(main_viewport.WorkPos);
	ImGui::SetNextWindowSize(main_viewport.WorkSize);
	constexpr ImGuiWindowFlags kWorkspaceFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
	ImGui::Begin("Editor Workspace", nullptr, kWorkspaceFlags);

	const float workspace_width = ImGui::GetContentRegionAvail().x;
	const float min_sidebar_width = std::min(220.0f * dpi_scale_, workspace_width * 0.35f);
	const float max_sidebar_width = std::max(min_sidebar_width, workspace_width * 0.55f);
	sidebar_width_ = std::clamp(sidebar_width_, min_sidebar_width, max_sidebar_width);
	const float spacing = 2.0f * ImGui::GetStyle().ItemSpacing.x;
	const float viewport_width = std::max(1.0f, workspace_width - sidebar_width_ - kSplitterWidth * dpi_scale_ - spacing);
	const bool visible = ImGui::BeginChild("Viewport", ImVec2(viewport_width, 0.0f), ImGuiChildFlags_Borders,
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
	viewport_size_ = {};
	if (visible)
	{
		drawViewportToolbar();
		const ImVec2 size = ImGui::GetContentRegionAvail();
		viewport_size_ = { static_cast<uint32_t>(std::max(0.0f, size.x)), static_cast<uint32_t>(std::max(0.0f, size.y)) };
	}

	return viewport_size_;
}


bool EditorWorkspace::drawViewport(const render::ITexture* texture, scene::Scene& scene, const scene::Camera& camera)
{
	bool viewport_hovered = false;
	bool gizmo_active = false;
	if (texture && viewport_size_.width > 0 && viewport_size_.height > 0)
	{
		const ImVec2 image_size(static_cast<float>(viewport_size_.width), static_cast<float>(viewport_size_.height));
		ImGui::Image(reinterpret_cast<ImTextureID>(texture), image_size);
		viewport_hovered = ImGui::IsItemHovered();
		const std::shared_ptr<scene::StaticMeshActor> actor = selection_.lock();
		if (actor && !camera_active_)
		{
			gizmo_active = drawGizmo(*actor, camera);
		}
	}
	ImGui::EndChild();

	if (!texture || !ImGui::IsMouseDown(ImGuiMouseButton_Right))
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
	const std::shared_ptr<scene::StaticMeshActor> selected_actor = drawOutliner(scene);
	ImGui::EndChild();

	ImGui::BeginChild("Details", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
	ImGui::SeparatorText("Details");
	if (selected_actor)
	{
		drawDetails(*selected_actor);
	}
	else
	{
		ImGui::TextDisabled("Select an object in Outliner.");
	}
	ImGui::EndChild();
	ImGui::EndChild();
	ImGui::End();
	return camera_active_;
}


void EditorWorkspace::drawViewportToolbar()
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

	draw_button("##Move", "Move", EGizmoOperation::kMove);
	draw_button("##Rotate", "Rotate", EGizmoOperation::kRotate);
	draw_button("##Scale", "Scale", EGizmoOperation::kScale);
}


bool EditorWorkspace::drawGizmo(scene::StaticMeshActor& actor, const scene::Camera& camera) const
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
	}

	return active;
}


std::shared_ptr<scene::StaticMeshActor> EditorWorkspace::drawOutliner(scene::Scene& scene)
{
	ImGui::SeparatorText("Outliner");
	const std::vector<std::shared_ptr<scene::StaticMeshActor>>& actors = scene.getStaticMeshActors();
	std::shared_ptr<scene::StaticMeshActor> selected_actor = selection_.lock();
	if (std::find(actors.begin(), actors.end(), selected_actor) == actors.end())
	{
		selected_actor.reset();
		selection_.reset();
	}

	if (ImGui::Button("Add Model..."))
	{
		const std::filesystem::path path = browseModelFile();
		if (!path.empty())
		{
			const std::string filename = utility::translateWStringToString(path.filename().wstring());
			std::shared_ptr<scene::StaticMeshActor> added_actor = scene::SceneLoader::addModel(scene,
				utility::translateWStringToString(path.wstring()), utility::translateWStringToString(path.stem().wstring()));
			if (added_actor)
			{
				selected_actor = std::move(added_actor);
				selectActor(selected_actor);
				model_error_.clear();
			}
			else
			{
				model_error_ = "Could not load model: " + filename;
			}
		}
	}

	ImGui::SameLine();
	ImGui::BeginDisabled(!selected_actor);
	if (ImGui::Button("Remove"))
	{
		scene.removeActor(selected_actor);
		selection_.reset();
		selected_actor.reset();
	}
	ImGui::EndDisabled();
	if (!model_error_.empty())
	{
		ImGui::TextWrapped("%s", model_error_.c_str());
	}

	ImGui::Separator();
	for (const std::shared_ptr<scene::StaticMeshActor>& actor : actors)
	{
		ImGui::PushID(actor.get());
		if (ImGui::Selectable(actor->getName().c_str(), actor == selected_actor))
		{
			selected_actor = actor;
			selectActor(actor);
		}
		ImGui::PopID();
	}

	return selected_actor;
}


void EditorWorkspace::selectActor(const std::shared_ptr<scene::StaticMeshActor>& actor)
{
	selection_ = actor;
	displayed_rotation_ = actor->getTransform().rotation;
	rotation_degrees_ = translateRotationToEulerDegrees(displayed_rotation_.toMatrix4x4());
}


void EditorWorkspace::drawDetails(scene::StaticMeshActor& actor)
{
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
}

} // namespace editor
