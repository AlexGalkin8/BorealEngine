#include "editorworkspace.h"
#include "assetpreview.hpp"
#include "gridmovement.h"
#include "levelstorage.h"
#include "projectbrowser.h"
#include "projectdescriptor.h"

#include <engine/about.h>
#include <engine/asset/scenegeometry.h>
#include <engine/asset/meshasset.h>
#include <engine/asset/sceneasset.h>
#include <engine/scene/sceneproducts.h>
#include <engine/asset/materialasset.h>
#include <engine/scene/resourcemanager.h>
#include <engine/core/asset/hdrimageloader.h>
#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>
#include <engine/math/math_utils.h>
#include <engine/math/ray.h>
#include <engine/platform/window.h>
#include <engine/render/debug/viewportguides.h>
#include <engine/render/renderer.h>
#include <engine/render/interface/texture.h>
#include <engine/scene/camera.h>
#include <engine/scene/common.h>
#include <engine/scene/foliage.h>
#include <engine/scene/fpscamera.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>
#include <engine/scene/terrain.h>

#include <imgui.h>
#include <ImGuizmo.h>
#include <stb_image.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <span>
#include <utility>
#include <vector>

#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>


namespace editor
{
namespace {

using render::projectViewportPosition;
using render::projectViewportSegment;

constexpr char kLevelLoadingPopup[] = "Level Loading";
constexpr wchar_t kBinaryMeshFilter[] = L"Boreal mesh (*.bmesh)\0*.bmesh\0";
constexpr wchar_t kModelPickerFilter[] = L"Model files (*.glb;*.gltf;*.obj;*.fbx)\0*.glb;*.gltf;*.obj;*.fbx\0";
constexpr float kSplitterWidth = 10.0f;
constexpr float kFontSize = 17.0f;
constexpr float kMinScaleMagnitude = 0.001f;
constexpr float kMinViewportCameraSpeed = 0.05f;
constexpr float kMaxCameraSpeed = 10000.0f;
constexpr float kViewportCameraWheelScale = 1.25f;
constexpr float kGridSteps[] = { 0.25f, 0.5f, 1.0f, 2.0f, 5.0f };
constexpr const char* kGridStepLabels[] = { "0.25 m", "0.5 m", "1 m", "2 m", "5 m" };
static_assert(std::size(kGridSteps) == std::size(kGridStepLabels));


void drawTerrainDimensions(uint32_t chunks)
{
	const float size = chunks * scene::Terrain::kCellsPerChunk * scene::Terrain::kCellSize;
	ImGui::Text("%.0f x %.0f m, %u x %u chunks", size, size, chunks, chunks);
}


math::Ray viewportRay(const scene::Camera& camera, const ImVec2& minimum, const ImVec2& maximum)
{
	const ImVec2 mouse = ImGui::GetMousePos();
	const float ndc_x = 2.0f * (mouse.x - minimum.x) / (maximum.x - minimum.x) - 1.0f;
	const float ndc_y = 1.0f - 2.0f * (mouse.y - minimum.y) / (maximum.y - minimum.y);
	const math::Vector4 near_point = camera.buildInverseViewProjection(camera.getPosition()) * math::Vector4(ndc_x, ndc_y, 0.0f, 1.0f);
	const math::Vector3 origin = math::Vector3(near_point.x, near_point.y, near_point.z) / near_point.w;
	return { origin, math::normalize(origin - camera.getPosition()) };
}


std::optional<math::Vector3> hitViewportTerrain(const scene::Terrain& terrain, const scene::Camera& camera,
	const ImVec2& minimum, const ImVec2& maximum)
{
	const math::Ray ray = viewportRay(camera, minimum, maximum);
	const std::optional<math::Vector3> hit = terrain.raycast(ray.origin, ray.direction);
	ImVec2 projected;
	return hit && projectViewportPosition(camera.getViewProjectionMatrix(), *hit, minimum, maximum, projected) ? hit : std::nullopt;
}


std::optional<math::Vector3> hitPlacementSurface(const scene::Scene& scene, const scene::Camera& camera,
	const ImVec2& minimum, const ImVec2& maximum)
{
	if (const auto* terrain = scene.getTerrain())
	{
		return hitViewportTerrain(*terrain, camera, minimum, maximum);
	}
	const math::Ray ray = viewportRay(camera, minimum, maximum);
	scene::StaticMeshRayHit hit{};
	if (scene.raycastClosest(ray, 0.f, camera.getFarPlane(), hit))
	{
		return ray.origin + ray.direction * static_cast<float>(hit.t);
	}

	// Empty levels can use the world grid before the first mesh exists.
	if (std::abs(ray.direction.y) > 1e-6f)
	{
		const float t = -ray.origin.y / ray.direction.y;
		if (t > 0.f && t <= camera.getFarPlane())
		{
			return ray.origin + ray.direction * t;
		}
	}
	return std::nullopt;
}


void drawTerrainBrushOutline(const scene::Terrain& terrain, const math::Matrix4x4& view_projection, const math::Vector2& start,
	const math::Vector2& end, float radius, const ImVec2& minimum, const ImVec2& maximum, float thickness,
	ImU32 color = IM_COL32(108, 234, 255, 255))
{
	constexpr uint32_t kArcSteps = 16;
	const math::Vector2 span = end - start;
	const float angle = std::atan2(span.y, span.x);
	const math::Vector2 side(-std::sin(angle) * radius, std::cos(angle) * radius);
	ImDrawList& draw_list = *ImGui::GetWindowDrawList();
	const auto draw_edge = [&](const math::Vector2& a, const math::Vector2& b)
	{
		const std::optional<float> height_a = terrain.getSurfaceHeight(a.x, a.y);
		const std::optional<float> height_b = terrain.getSurfaceHeight(b.x, b.y);
		ImVec2 screen_a;
		ImVec2 screen_b;
		if (height_a && height_b && projectViewportSegment(view_projection,
			{ a.x, *height_a, a.y }, { b.x, *height_b, b.y }, minimum, maximum, screen_a, screen_b))
		{
			draw_list.AddLine(screen_a, screen_b, color, thickness);
		}
	};
	const auto draw_cap = [&](const math::Vector2& center, float first_angle, math::Vector2 previous)
	{
		for (uint32_t step = 1; step <= kArcSteps; ++step)
		{
			const float angle_at_step = first_angle + math::constants::kPi * static_cast<float>(step) / kArcSteps;
			const math::Vector2 point = center + math::Vector2(std::cos(angle_at_step), std::sin(angle_at_step)) * radius;
			draw_edge(previous, point);
			previous = point;
		}
	};

	draw_list.PushClipRect(minimum, maximum, true);
	draw_cap(start, angle + math::constants::kHalfPi, start + side);
	draw_cap(end, angle - math::constants::kHalfPi, end - side);
	const uint32_t side_steps = static_cast<uint32_t>(std::ceil(span.length() / scene::Terrain::kCellSize));
	math::Vector2 previous = start;
	for (uint32_t step = 1; step <= side_steps; ++step)
	{
		const math::Vector2 point = start + span * (static_cast<float>(step) / static_cast<float>(side_steps));
		draw_edge(previous + side, point + side);
		draw_edge(previous - side, point - side);
		previous = point;
	}
	draw_list.PopClipRect();
}


void drawTerrainHeightGuide(const math::Matrix4x4& view_projection, const math::Vector3& hit, float target_height, float radius,
	const ImVec2& minimum, const ImVec2& maximum, float dpi_scale)
{
	constexpr ImU32 kGuideColor = IM_COL32(255, 201, 103, 255);
	constexpr uint32_t kSegments = 32;
	ImDrawList& draw_list = *ImGui::GetWindowDrawList();
	draw_list.PushClipRect(minimum, maximum, true);
	const auto draw_edge = [&](const math::Vector3& a, const math::Vector3& b)
	{
		ImVec2 screen_a;
		ImVec2 screen_b;
		if (projectViewportSegment(view_projection, a, b, minimum, maximum, screen_a, screen_b))
		{
			draw_list.AddLine(screen_a, screen_b, kGuideColor, dpi_scale);
		}
	};

	const math::Vector3 target(hit.x, target_height, hit.z);
	if (radius > 0.0f)
	{
		draw_edge(hit, target);
		math::Vector3 previous = target + math::Vector3(radius, 0.0f, 0.0f);
		for (uint32_t step = 1; step <= kSegments; ++step)
		{
			const float angle = math::constants::kTwoPi * static_cast<float>(step) / kSegments;
			const math::Vector3 point = target + math::Vector3(radius * std::cos(angle), 0.0f, radius * std::sin(angle));
			draw_edge(previous, point);
			previous = point;
		}
	}
	ImVec2 screen;
	if (projectViewportPosition(view_projection, target, minimum, maximum, screen))
	{
		const std::string label = std::format("Y {:.2f} m", target_height);
		draw_list.AddText(ImVec2(screen.x + 8.0f * dpi_scale, screen.y - 12.0f * dpi_scale), kGuideColor, label.c_str());
	}
	draw_list.PopClipRect();
}


bool matchesOutlinerSearch(std::string_view label, std::string_view query)
{
	return query.empty() || std::search(label.begin(), label.end(), query.begin(), query.end(), [](unsigned char lhs, unsigned char rhs)
	{
		return std::tolower(lhs) == std::tolower(rhs);
	}) != label.end();
}


bool matchesActor(const scene::StaticMeshActor& actor, std::string_view query)
{
	return matchesOutlinerSearch(actor.getName(), query) || matchesOutlinerSearch("Mesh Renderer", query) ||
		matchesOutlinerSearch(actor.getMaterial().name, query) ||
		(actor.getComponent<scene::PointLightComponent>() && matchesOutlinerSearch("Point Light", query)) ||
		(actor.getComponent<scene::AreaLightComponent>() && matchesOutlinerSearch("Area Light", query));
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


bool isFinite(const float (&values)[3])
{
	return std::isfinite(values[0]) && std::isfinite(values[1]) && std::isfinite(values[2]);
}


EGridMove translateMoveHandleToGridMove(ImGuizmo::MOVETYPE handle)
{
	switch (handle)
	{
	case ImGuizmo::MT_MOVE_X: return EGridMove::kX;
	case ImGuizmo::MT_MOVE_Y: return EGridMove::kY;
	case ImGuizmo::MT_MOVE_Z: return EGridMove::kZ;
	case ImGuizmo::MT_MOVE_YZ: return EGridMove::kYZ;
	case ImGuizmo::MT_MOVE_ZX: return EGridMove::kZX;
	case ImGuizmo::MT_MOVE_XY: return EGridMove::kXY;
	case ImGuizmo::MT_MOVE_SCREEN: return EGridMove::kScreen;
	default: return EGridMove::kNone;
	}
}


bool manipulateGizmo(const scene::Camera& camera, ImGuizmo::OPERATION operation, ImGuizmo::MODE mode,
	math::Matrix4x4& matrix, float grid_step)
{
	const math::Vector3 current(matrix.at(0, 3), matrix.at(1, 3), matrix.at(2, 3));
	// ImGuizmo clears the active handle on release, even when that frame changes the matrix.
	const ImGuizmo::MOVETYPE held_handle = ImGuizmo::GetActiveMoveType();
	const bool changed = ImGuizmo::Manipulate(camera.getViewMatrix().flat, camera.getProjectionMatrix().flat, operation, mode, matrix.flat);
	if (changed && operation == ImGuizmo::TRANSLATE && grid_step > 0.0f)
	{
		const ImGuizmo::MOVETYPE handle = held_handle != ImGuizmo::MT_NONE ? held_handle : ImGuizmo::GetActiveMoveType();
		const math::Vector3 requested(matrix.at(0, 3), matrix.at(1, 3), matrix.at(2, 3));
		const math::Vector3 snapped = snapGridPosition(current, requested, translateMoveHandleToGridMove(handle), grid_step);
		matrix.at(0, 3) = snapped.x;
		matrix.at(1, 3) = snapped.y;
		matrix.at(2, 3) = snapped.z;
	}
	return changed;
}


std::filesystem::path browseSceneAsset(const wchar_t* filter, const wchar_t* title, const wchar_t* initial_directory = nullptr)
{
	std::wstring filename(32768, L'\0');
	OPENFILENAMEW options = {};
	options.lStructSize = sizeof(options);
	options.hwndOwner = GetActiveWindow();
	options.lpstrFilter = filter;
	options.lpstrFile = filename.data();
	options.nMaxFile = static_cast<DWORD>(filename.size());
	options.lpstrTitle = title;
	options.lpstrInitialDir = initial_directory;
	options.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
	return GetOpenFileNameW(&options) ? std::filesystem::path(filename.c_str()) : std::filesystem::path{};
}


std::vector<uint16_t> readTerrainHeightmap(const std::filesystem::path& path)
{
	constexpr std::array<stbi_uc, 16> kPngHeader = { 137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R' };
	constexpr int kSmallSide = static_cast<int>(scene::Terrain::samplesPerAxis(scene::Terrain::ESize::k64Meters));
	constexpr int kLargeSide = static_cast<int>(scene::Terrain::samplesPerAxis(scene::Terrain::ESize::k128Meters));
	constexpr std::streamoff kMaxFileSize = 16 * 1024 * 1024;
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	const std::streamoff size = file.tellg();
	if (size < 33 || size > kMaxFileSize)
	{
		return {};
	}

	std::vector<stbi_uc> encoded(static_cast<size_t>(size));
	file.seekg(0);
	const int encoded_size = static_cast<int>(size);
	int width = 0;
	int height = 0;
	int channels = 0;
	if (!file.read(reinterpret_cast<char*>(encoded.data()), size) ||
		!std::ranges::equal(kPngHeader, std::span(encoded).first(kPngHeader.size())) || encoded[24] != 16 || encoded[25] != 0 ||
		!stbi_info_from_memory(encoded.data(), encoded_size, &width, &height, &channels) ||
		(width != kSmallSide && width != kLargeSide) || height != width || channels != 1)
	{
		return {};
	}

	const std::unique_ptr<stbi_us, decltype(&stbi_image_free)> pixels(
		stbi_load_16_from_memory(encoded.data(), encoded_size, &width, &height, &channels, 1), stbi_image_free);
	if (!pixels || (width != kSmallSide && width != kLargeSide) || height != width)
	{
		return {};
	}
	return std::vector<uint16_t>(pixels.get(), pixels.get() + static_cast<size_t>(width) * height);
}


bool isLevelNameValid(std::string_view name)
{
	return !name.empty() && name.front() != ' ' && name.back() != ' ' &&
		name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_ -") == std::string_view::npos;
}


std::filesystem::path getLevelPath(std::string_view data_root, const std::string& name)
{
	const auto root = asset::assetPath(std::string(data_root));
	const auto binary = root / asset::sceneRelativePath(root, asset::assetPath(name));
	const auto legacy = root / scene::kScenesDirectory / asset::assetPath(name) / asset::assetPath(name + ".json");
	std::error_code ec;
	return std::filesystem::is_regular_file(binary, ec) || !std::filesystem::is_regular_file(legacy, ec) ? binary : legacy;
}


// Resolve the selected model in this project before registering its geometry for placement.
std::string prepareEditorModel(scene::Scene& scene, const std::filesystem::path& root, const std::filesystem::path& path, bool binary)
{
	if (!binary) return utility::translateWStringToString(path.wstring());
	const auto info = asset::inspectMeshAsset(path);
	asset::AssetRegistry registry;
	if (!info || !registry.scan(root, asset::EScanMode::kReadOnly, false)) return {};
	const auto found = registry.meshProducts().find(info->id);
	std::error_code ec;
	if (found == registry.meshProducts().end() || !std::filesystem::equivalent(path, registry.root() / found->second, ec)) return {};
	const auto ref = asset::defaultMeshReference(registry, info->id);
	asset::LoadedModelData model;
	if (!ref || !asset::loadSceneMesh(registry, *ref, model)) return {};
	const auto key = asset::assetPathText(registry.root()) + "/cooked/" + ref->key();
	scene.getResourceManager().registerCookedModel(key, info->id, std::move(model));
	return key;
}


// Keep controls reachable when the sidebar leaves little room for the viewport.
void placeToolbarItem(float width)
{
	const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
	if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right)
	{
		ImGui::SameLine();
	}
}


bool toolbarButton(const char* label)
{
	placeToolbarItem(ImGui::CalcTextSize(label).x + 2.0f * ImGui::GetStyle().FramePadding.x);
	return ImGui::Button(label);
}


float toolbarCheckboxWidth(const char* label)
{
	return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(label).x;
}


void drawSidebarHeader(const char* title, const std::string& caption)
{
	const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
	ImGui::TextUnformatted(title);
	const float offset = right - ImGui::CalcTextSize(caption.c_str()).x;
	if (!caption.empty() && offset > ImGui::GetCursorPosX() + ImGui::CalcTextSize(title).x + ImGui::GetFontSize())
	{
		ImGui::SameLine(offset);
		ImGui::TextDisabled("%s", caption.c_str());
	}
	ImGui::Separator();
}


void saveLayoutValue(const wchar_t* key, long value)
{
	const auto layout = getEditorDataPath(L"layout.ini");
	std::error_code error;
	if (!layout.empty())
	{
		std::filesystem::create_directories(layout.parent_path(), error);
	}
	if (layout.empty() || error || !WritePrivateProfileStringW(L"Workspace", key, std::to_wstring(value).c_str(), layout.c_str()))
	{
		LOG_WARNING("Editor", "Could not save the editor layout.");
	}
}


float updateLayoutSplit(const wchar_t* key, float& ratio, float& drag_start, float drag, float extent, float minimum, float maximum)
{
	if (ImGui::IsItemActivated())
	{
		drag_start = ratio;
	}
	const bool released = ImGui::IsItemDeactivated();
	if (ImGui::IsItemActive() || released)
	{
		const float start = std::clamp(extent * drag_start, minimum, maximum);
		ratio = drag == 0.f ? drag_start : std::clamp(start + drag, minimum, maximum) / extent;
	}
	if (released && ratio != drag_start)
	{
		saveLayoutValue(key, std::lround(ratio * 1000.f));
	}
	return std::clamp(extent * ratio, minimum, maximum);
}


float clampSidebarWidth(float width, float dpi_scale)
{
	const float workspace_width = ImGui::GetWindowWidth() - 2.0f * ImGui::GetStyle().WindowPadding.x;
	const float minimum = std::min(220.0f * dpi_scale, workspace_width * 0.35f);
	return std::clamp(width, minimum, std::max(minimum, workspace_width * 0.55f));
}


constexpr ImGuiTreeNodeFlags kOutlinerLeaf = ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;


struct AxisEdit
{
	ImGuiID id = 0;
	bool activated = false;
	bool active = false;
};


bool beginTransformTable()
{
	if (!ImGui::BeginTable("Transform fields", 4, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings))
		return false;

	ImGui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Rotation").x + 3.f);
	for (const auto* axis : { "X", "Y", "Z" })
		ImGui::TableSetupColumn(axis, ImGuiTableColumnFlags_WidthStretch);
	ImGui::TableNextColumn();
	for (const auto* axis : { "X", "Y", "Z" })
	{
		ImGui::TableNextColumn();
		ImGui::TextDisabled("%s", axis);
	}
	return true;
}


bool drawAxisRow(const char* label, math::Vector3& value, float speed, const char* hint, AxisEdit* edit = nullptr)
{
	ImGui::TableNextColumn();
	ImGui::AlignTextToFramePadding();
	ImGui::TextUnformatted(label);
	ImGui::SetItemTooltip("%s", hint);
	ImGui::PushID(label);
	float values[] = { value.x, value.y, value.z };
	bool changed = false;
	for (int axis = 0; axis < 3; ++axis)
	{
		ImGui::TableNextColumn();
		ImGui::PushID(axis);
		ImGui::SetNextItemWidth(-1.f);
		if (ImGui::DragFloat("##value", &values[axis], speed, 0.f, 0.f, "%.3f"))
		{
			changed = true;
			if (edit) *edit = { ImGui::GetItemID(), ImGui::IsItemActivated(), ImGui::IsItemActive() };
		}
		ImGui::PopID();
	}
	ImGui::PopID();
	if (!changed || !isFinite(values)) return false;
	value = { values[0], values[1], values[2] };
	return true;
}


bool drawTransformFields(math::Vector3& position, math::Vector3& angles, math::Vector3& scale, bool node = false)
{
	if (!beginTransformTable()) return false;
	bool changed = drawAxisRow("Position", position, .01f, "Position in scene units");
	changed |= drawAxisRow("Rotation", angles, .25f, node ? "Offset from imported rotation in degrees" : "Rotation in degrees");
	if (drawAxisRow("Scale", scale, .01f, node ? "Multiplier of imported scale" : "Scale per axis"))
	{
		for (auto* axis : { &scale.x, &scale.y, &scale.z })
			*axis = std::copysign(std::max(std::abs(*axis), kMinScaleMagnitude), *axis);
		changed = true;
	}
	ImGui::EndTable();
	return changed;
}

} // namespace


EditorWorkspace::EditorWorkspace(const std::filesystem::path& settings_path, const std::filesystem::path& project)
	: settings_path_(settings_path)
	, level_packager_(project)
{
	const auto layout = getEditorDataPath(L"layout.ini");
	if (!layout.empty())
	{
		const UINT width = GetPrivateProfileIntW(L"Workspace", L"SidebarWidth", 0, layout.c_str());
		if (width > 0 && width <= 16384)
		{
			sidebar_width_ = static_cast<float>(width);
		}
		const auto read_ratio = [&](const wchar_t* key, float fallback)
		{
			const UINT value = GetPrivateProfileIntW(L"Workspace", key, 0, layout.c_str());
			return value > 0 && value < 1000 ? static_cast<float>(value) / 1000.f : fallback;
		};
		outliner_name_ratio_ = read_ratio(L"OutlinerNamePermille", outliner_name_ratio_);
		outliner_height_ratio_ = read_ratio(L"OutlinerHeightPermille", outliner_height_ratio_);

		const auto read_flag = [&](const wchar_t* key, bool& flag)
		{
			wchar_t text[3]{};
			if (GetPrivateProfileStringW(L"Workspace", key, L"", text, 3, layout.c_str()) == 1 && (text[0] == L'0' || text[0] == L'1'))
			{
				flag = text[0] == L'1';
			}
		};
		read_flag(L"ShowWorldGrid", show_world_grid_);
		read_flag(L"SnapToGrid", snap_to_grid_);
		read_flag(L"ShowLightGuides", show_light_guides_);
		read_flag(L"ShowCameraGuide", show_camera_guide_);
		read_flag(L"ShowShadowCoverage", show_shadow_coverage_);

		// Store distances rather than combo indices so reordering the menu keeps the same spacing.
		const auto read_step = [&](const wchar_t* key, int& index)
		{
			const UINT cm = GetPrivateProfileIntW(L"Workspace", key, 0, layout.c_str());
			for (size_t i = 0; i < std::size(kGridSteps); ++i)
			{
				if (cm == static_cast<UINT>(std::lround(kGridSteps[i] * 100.f)))
				{
					index = static_cast<int>(i);
					break;
				}
			}
		};
		read_step(L"GridSpacingCm", world_grid_step_index_);
		read_step(L"SnapStepCm", grid_snap_step_index_);
		const float speed = GetPrivateProfileIntW(L"Workspace", L"ViewportSpeedMmPerSecond", 0, layout.c_str()) / 1000.f;
		if (speed >= kMinViewportCameraSpeed && speed <= kMaxCameraSpeed)
		{
			viewport_camera_speed_ = speed;
		}
	}
}


EditorWorkspace::~EditorWorkspace()
{
	// Avoid writes during camera navigation and leave the scene default alone until the user edits it.
	if (viewport_speed_edited_)
	{
		saveLayoutValue(L"ViewportSpeedMmPerSecond", std::lround(viewport_camera_speed_ * 1000.f));
	}
}


bool EditorWorkspace::confirmClose(const scene::Scene& scene, std::string_view level_name)
{
	if (!confirmCloseModel()) return false;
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


engine::IViewportHost::Frame EditorWorkspace::beginViewport(
	bool playing, bool fullscreen, bool can_keep_play_terrain, const Levels& levels, const scene::Scene& scene)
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
	data_root_ = std::filesystem::path(utility::translateStringToWString(std::string(levels.data_root)));
	if (active_scene_name_ != levels.active)
	{
		active_scene_name_ = levels.active;
		terrain_stroke_.reset();
		picking_flatten_height_ = false;
		place_objects_active_ = false;
		placement_model_.reset();
		placement_asset_ = {};
		placement_error_.clear();
		foliage_stroke_.reset();
		foliage_error_.clear();
		terrain_material_error_.clear();
		heightmap_samples_.clear();
		heightmap_error_.clear();
		reveal_selection_ = false;
		isolate_selected_mesh_ = false;
		outliner_ = loadOutlinerLayout(active_level_path_, scene);
		model_menu_ = false;
		model_document_.reset();
		open_model_.clear();
		import_source_.clear();
		folder_dialog_requested_ = false;
		scene_selection_ = ESceneSelection::kNone;
		selection_.reset();
		selected_node_index_ = asset::ModelNode::kNoParent;
		model_error_.clear();
		environment_error_.clear();
		scene_object_requested_ = ESceneSelection::kNone;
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
	drawMenuBar(playing, can_keep_play_terrain, levels, scene, frame);
	drawLevelDialogs(levels, scene, frame);
	drawLevelLoadingWindow(levels, frame.scene_name);
	drawPackageDialogs(levels, scene);

	const float workspace_width = ImGui::GetContentRegionAvail().x;
	const float sidebar_width = clampSidebarWidth(sidebar_width_ * dpi_scale_, dpi_scale_);
	const float spacing = 2.0f * ImGui::GetStyle().ItemSpacing.x;
	const float viewport_width = std::max(1.0f, workspace_width - sidebar_width - kSplitterWidth * dpi_scale_ - spacing);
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


void EditorWorkspace::applyPlayTerrain(scene::Scene& scene, std::shared_ptr<const scene::Terrain> terrain)
{
	applyTerrainEdit("Keep Play Terrain Changes", scene, std::move(terrain));
}


bool EditorWorkspace::drawViewport(const render::ITexture* texture, scene::Scene& scene, scene::Camera& camera, bool playing)
{
	placement_preview_visible_ = false;
	if (fullscreen_viewport_)
	{
		terrain_stroke_.reset();
		foliage_stroke_.reset();
		picking_flatten_height_ = false;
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
		if (!terrain_editor_active_ && !place_objects_active_ && !foliage_editor_active_)
		{
			placeSceneObject(scene, camera);
		}
		if (!hasSceneObject(scene, scene_selection_))
		{
			scene_selection_ = ESceneSelection::kNone;
		}
	}

	const bool terrain_mode = !playing && terrain_editor_active_;
	const bool placement_mode = !playing && place_objects_active_;
	const bool foliage_mode = !playing && foliage_editor_active_;
	const bool edit_objects = !playing && !terrain_mode && !placement_mode && !foliage_mode;
	if (placement_mode && !about_visible_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
	{
		place_objects_active_ = false;
	}
	if (foliage_mode && !about_visible_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
	{
		if (foliage_stroke_)
		{
			foliage_stroke_.reset();
		}
		else
		{
			foliage_editor_active_ = false;
		}
	}
	const bool show_terrain_tool = terrain_mode && terrain_tool_ != ETerrainTool::kNone && scene.getTerrain() && texture &&
		viewport_size_.width > 0 && viewport_size_.height > 0 && debug_view_ == render::EDebugRenderView::kFinal;
	const bool show_foliage_tool = foliage_mode && foliage_editor_active_ && scene.getTerrain() && scene.getFoliage() &&
		scene.getFoliage()->model && texture &&
		viewport_size_.width > 0 && viewport_size_.height > 0 && debug_view_ == render::EDebugRenderView::kFinal;
	if (!show_terrain_tool)
	{
		terrain_stroke_.reset();
		picking_flatten_height_ = false;
	}
	if (!show_foliage_tool)
	{
		foliage_stroke_.reset();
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
		const ImTextureID image = reinterpret_cast<ImTextureID>(texture);
		if (show_terrain_tool || show_foliage_tool)
		{
			ImGui::InvisibleButton(show_foliage_tool ? "##FoliageBrushViewport" : "##TerrainBrushViewport", image_size);
		}
		else
		{
			ImGui::Image(image, image_size);
		}
		viewport_hovered = ImGui::IsItemHovered();
		const ImVec2 minimum = ImGui::GetItemRectMin();
		const ImVec2 maximum = ImGui::GetItemRectMax();
		viewport_min_ = { minimum.x, minimum.y };
		viewport_max_ = { maximum.x, maximum.y };
		if (show_terrain_tool)
		{
			ImGui::GetWindowDrawList()->AddImage(image, minimum, maximum);
			updateTerrainTool(scene, camera, viewport_hovered);
		}
		if (show_foliage_tool)
		{
			ImGui::GetWindowDrawList()->AddImage(image, minimum, maximum);
			updateFoliageTool(scene, camera, viewport_hovered);
		}
		if (place_objects_active_ && !playing && debug_view_ == render::EDebugRenderView::kFinal)
		{
			updateObjectPlacement(scene, camera, viewport_hovered);
		}
		if (edit_objects)
		{
			viewport_draw_list_ = ImGui::GetWindowDrawList();
		}
		const std::shared_ptr<scene::StaticMeshActor> actor = selection_.lock();
		const bool transform_selected = (actor && !selected_component_.isValid()) || scene_selection_ == ESceneSelection::kGroup;
		if (edit_objects && transform_selected && !camera_active_ && debug_view_ == render::EDebugRenderView::kFinal)
		{
			gizmo_active = !actor || selected_node_index_ == asset::ModelNode::kNoParent
				? drawGizmo(scene, actor.get(), camera) : drawModelNodeGizmo(*actor, camera);
		}
		if (edit_objects && show_light_guides_ && debug_view_ == render::EDebugRenderView::kFinal)
		{
			if (scene_selection_ == ESceneSelection::kDirectionalLight)
			{
				gizmo_active = drawDirectionalLightGuide(scene.getDirectionalLight(), camera);
			}
		}
		if (edit_objects && !camera_active_ && debug_view_ == render::EDebugRenderView::kFinal &&
			gizmo_operation_ == EGizmoOperation::kMove)
		{
			gizmo_active |= drawPositionGizmo(scene, camera);
		}
		const bool light_picked = edit_objects && show_light_guides_ && debug_view_ == render::EDebugRenderView::kFinal &&
			drawLightGuides(scene, camera, viewport_hovered && !camera_active_ && !gizmo_active);
		const bool can_pick = !light_picked && edit_objects && !camera_active_ && !gizmo_active && viewport_hovered &&
			debug_view_ == render::EDebugRenderView::kFinal && !ImGui::IsMouseDown(ImGuiMouseButton_Right);
		const bool camera_picked = edit_objects && show_camera_guide_ && scene.hasCamera() && debug_view_ == render::EDebugRenderView::kFinal &&
			drawCameraGuide(scene.getCamera(), camera, can_pick);
		const bool context_click = viewport_right_pressed_ && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
			ImGui::GetIO().MouseDragMaxDistanceSqr[ImGuiMouseButton_Right] < 16.f;
		if (can_pick && !camera_picked && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || context_click))
		{
			const ImVec2 mouse = ImGui::GetMousePos();
			const float x = (mouse.x - viewport_min_.x) / image_size.x;
			const float y = (mouse.y - viewport_min_.y) / image_size.y;
			if (x >= 0.0f && x < 1.0f && y >= 0.0f && y < 1.0f)
			{
				pick_context_ = context_click;
				pick_ctrl_ = !context_click && ImGui::GetIO().KeyCtrl;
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
	if (edit_objects) drawModelActions(scene);

	if (playing || !texture || !ImGui::IsMouseDown(ImGuiMouseButton_Right))
	{
		camera_active_ = false;
		viewport_right_pressed_ = false;
	}
	else
	{
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
			viewport_right_pressed_ = viewport_hovered && !gizmo_active;
		// Keep the cursor free for a context click until the user starts navigating.
		if (viewport_right_pressed_ && (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 4.f) ||
			ImGui::GetIO().MouseDownDuration[ImGuiMouseButton_Right] >= 0.25f || ImGui::GetIO().MouseWheel != 0.f))
			camera_active_ = true;
	}
	if (!playing && camera.getType() == scene::ECameraType::kFps)
	{
		scene::FpsCamera& viewport_camera = static_cast<scene::FpsCamera&>(camera);
		if (viewport_camera_speed_ < 0.0f)
		{
			viewport_camera_speed_ = viewport_camera.getMoveSpeed();
		}
		const float wheel = ImGui::GetIO().MouseWheel;
		if (camera_active_ && wheel != 0.0f && std::isfinite(wheel))
		{
			const float speed = std::clamp(viewport_camera_speed_, kMinViewportCameraSpeed, kMaxCameraSpeed);
			viewport_camera_speed_ = std::clamp(speed * std::pow(kViewportCameraWheelScale, wheel), kMinViewportCameraSpeed, kMaxCameraSpeed);
			viewport_speed_edited_ = true;
		}
		viewport_camera.setMoveSpeed(viewport_camera_speed_);
	}

	ImGui::SameLine();
	ImGui::InvisibleButton("Resize sidebar", ImVec2(kSplitterWidth * dpi_scale_, std::max(1.0f, ImGui::GetContentRegionAvail().y)));
	if (ImGui::IsItemActivated())
	{
		sidebar_drag_start_width_ = sidebar_width_;
	}
	const bool released = ImGui::IsItemDeactivated();
	if (ImGui::IsItemActive() || released)
	{
		const float drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f).x;
		const float start = clampSidebarWidth(sidebar_drag_start_width_ * dpi_scale_, dpi_scale_);
		sidebar_width_ = drag == 0.0f ? sidebar_drag_start_width_ : clampSidebarWidth(start - drag, dpi_scale_) / dpi_scale_;
	}
	if (released && sidebar_width_ != sidebar_drag_start_width_)
	{
		saveLayoutValue(L"SidebarWidth", std::lround(sidebar_width_));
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
	if (terrain_mode)
	{
		drawTerrainSidebar(scene);
	}
	else if (placement_mode && place_objects_active_)
	{
		drawPlacementSidebar(scene);
	}
	else if (foliage_mode && foliage_editor_active_)
	{
		drawFoliageSidebar(scene);
	}
	else
	{
		drawObjectSidebar(scene, playing);
	}
	ImGui::EndChild();
	const ImGuiIO& io = ImGui::GetIO();
	// The text queue also catches a short tap whose key-down state fell between input polls.
	const bool typed_focus_key = std::find(io.InputQueueCharacters.begin(), io.InputQueueCharacters.end(), 'f') != io.InputQueueCharacters.end();
	const bool focus_shortcut = !io.WantTextInput && !ImGui::IsAnyItemActive() &&
		!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) &&
		(ImGui::IsKeyPressed(ImGuiKey_F, false) || typed_focus_key) && io.KeyMods == ImGuiMod_None;
	if (edit_objects && texture && !camera_active_ && (focus_requested_ || focus_shortcut))
	{
		focusSelection(scene, camera);
	}
	focus_requested_ = false;
	if (gesture_gizmo_ ? !ImGui::IsMouseDown(ImGuiMouseButton_Left) : !ImGui::IsAnyItemActive())
	{
		gesture_open_ = false;
	}
	ImGui::End();
	if (!playing)
	{
		drawAssetBrowser(scene);
		drawModelTools();
		updateModelSelection(scene);
	}
	return playing ? play_input_active : camera_active_;
}


render::ViewportRenderSettings EditorWorkspace::getViewportRenderSettings() const
{
	render::ViewportRenderSettings settings;
	settings.debug_view = debug_view_;
	settings.show_world_grid = show_world_grid_;
	settings.world_grid_spacing = kGridSteps[world_grid_step_index_];
	settings.pick_x = pick_x_;
	settings.pick_y = pick_y_;
	if (!place_objects_active_ && !terrain_editor_active_ && !foliage_editor_active_ && debug_view_ == render::EDebugRenderView::kFinal)
		settings.selected_actors = outlined_actors_;
	if (place_objects_active_ && placement_preview_visible_)
	{
		settings.placement_preview = placement_model_;
	}
	if (!terrain_editor_active_ && !place_objects_active_ && !foliage_editor_active_ && isolate_selected_mesh_)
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
		const auto root = model_parents_.find(pick.actor->getParentId());
		if (root != model_parents_.end())
		{
			model_menu_ = pick_context_;
			selectGroup(root->second, pick_ctrl_);
		}
		else
		{
			selectActor(pick.actor);
			selected_node_index_ = pick.node;
		}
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
		recordEdit("Transform Actor", [actor, before](scene::Scene&) { actor->setTransform(before); },
			[actor, after](scene::Scene&) { actor->setTransform(after); }, canMergeTransform(gizmo));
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
	const size_t light_index = scene_selection_ == ESceneSelection::kPointLight ? selected_light_index_ : SIZE_MAX;
	const bool merge = gesture_open_ && gesture_actor_.lock() == actor && gesture_node_ == selected_node_index_ &&
		gesture_light_index_ == light_index && gesture_gizmo_ == gizmo;
	gesture_actor_ = actor;
	gesture_node_ = selected_node_index_;
	gesture_light_index_ = light_index;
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
	if (scene_selection_ == ESceneSelection::kTerrain && !scene.getTerrain())
	{
		scene_selection_ = ESceneSelection::kNone;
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


void EditorWorkspace::drawMenuBar(bool playing, bool can_keep_play_terrain, const Levels& levels, const scene::Scene& scene, Frame& frame)
{
	const bool dragging_gizmo = ImGuizmo::IsUsingAny() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
	const bool editing_text = ImGui::GetIO().WantTextInput || ImGui::IsAnyItemActive() || dragging_gizmo;
	const bool can_edit = !playing && !about_visible_ && levels.loading.empty() && !ImGui::IsPopupOpen(kLevelLoadingPopup);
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
				if (view.section) ImGui::SeparatorText(view.section);
				if (ImGui::MenuItem(view.label, nullptr, debug_view_ == view.mode))
				{
					debug_view_ = view.mode;
				}
				if (view.hint) ImGui::SetItemTooltip("%s", view.hint);
			}
			ImGui::EndMenu();
		}
		ImGui::MenuItem("Isolate Selected Mesh", nullptr, &isolate_selected_mesh_,
			!terrain_editor_active_ && !place_objects_active_ && !foliage_editor_active_ && (!selection_.expired() || isolate_selected_mesh_));
		if (ImGui::BeginMenu("Camera"))
		{
			if (ImGui::MenuItem("Camera Guide", nullptr, &show_camera_guide_))
			{
				saveLayoutValue(L"ShowCameraGuide", show_camera_guide_);
			}
			ImGui::SetNextItemWidth(115.0f * dpi_scale_);
			float speed = viewport_camera_speed_;
			if (ImGui::DragFloat("Viewport Camera Speed", &speed, 0.1f, kMinViewportCameraSpeed, kMaxCameraSpeed, "%.2f m/s",
				ImGuiSliderFlags_AlwaysClamp) &&
				std::isfinite(speed))
			{
				viewport_camera_speed_ = speed;
				viewport_speed_edited_ = true;
			}
			ImGui::SetItemTooltip("Hold the right mouse button in the viewport and scroll to adjust speed.");
			if (ImGui::MenuItem("Scene Camera Settings", nullptr, false, scene.hasCamera())) selectSceneItem(ESceneSelection::kCamera);
			ImGui::EndMenu();
		}
		ImGui::EndMenu();
	}
	if (ImGui::BeginMenu("Tools", can_edit))
	{
		ImGui::MenuItem("Asset Browser", nullptr, &asset_browser_visible_);
		frame.reload_shaders = ImGui::MenuItem("Reload Shaders");
		ImGui::SetItemTooltip("Recompile changed shaders and includes.");
		if (ImGui::MenuItem("Terrain Editor", nullptr, &terrain_editor_active_))
		{
			place_objects_active_ = false;
			foliage_editor_active_ = false;
			gesture_open_ = false;
		}
		if (ImGui::MenuItem("Place Objects", nullptr, &place_objects_active_))
		{
			terrain_editor_active_ = false;
			foliage_editor_active_ = false;
			if (place_objects_active_)
			{
				placement_waiting_for_cursor_move_ = false;
				debug_view_ = render::EDebugRenderView::kFinal;
				isolate_selected_mesh_ = false;
			}
			gesture_open_ = false;
		}
		if (ImGui::MenuItem("Foliage", nullptr, &foliage_editor_active_))
		{
			terrain_editor_active_ = false;
			place_objects_active_ = false;
			foliage_stroke_.reset();
			if (foliage_editor_active_)
			{
				debug_view_ = render::EDebugRenderView::kFinal;
				isolate_selected_mesh_ = false;
			}
			gesture_open_ = false;
		}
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
		if (playing && ImGui::MenuItem("Stop and Keep Terrain Changes", nullptr, false, can_keep_play_terrain))
		{
			frame.play_request = EPlayRequest::kStopAndKeepTerrain;
		}
		ImGui::EndMenu();
	}
	bool open_about = false;
	if (ImGui::BeginMenu("Help", !playing))
	{
		open_about = ImGui::MenuItem("About Boreal Engine");
		ImGui::EndMenu();
	}
	ImGui::EndMenuBar();
	about_visible_ = engine::drawAboutDialog(open_about);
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
		ImGui::TextUnformatted("The level file will be renamed with a .deleted suffix. Its assets will remain in place.");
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
	std::string error_message;
	if (!saveLevel(active_level_path_, scene, outliner_, error_message))
	{
		const std::wstring reason = error_message.empty() ? L"Could not save the current level." : utility::translateStringToWString(error_message);
		MessageBoxW(GetActiveWindow(), reason.c_str(), L"Boreal Editor", MB_OK | MB_ICONERROR);
		return false;
	}
	asset_refresh_pending_ = true;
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
	const bool terrain_mode = !playing && terrain_editor_active_;
	const bool placement_mode = !playing && place_objects_active_;
	const bool foliage_mode = !playing && foliage_editor_active_;
	ImGui::AlignTextToFramePadding();
	const char* title = terrain_mode ? "Terrain Editor" : placement_mode ? "Place Objects" : foliage_mode ? "Foliage" : "Viewport";
	ImGui::TextUnformatted(title);
	if (terrain_mode)
	{
		if (toolbarButton("Exit Terrain Editor"))
		{
			terrain_editor_active_ = false;
		}
	}
	else if (placement_mode || foliage_mode)
	{
		if (toolbarButton("Done"))
		{
			place_objects_active_ = false;
			foliage_editor_active_ = false;
		}
	}
	else
	{
		drawObjectToolbar(playing);
	}

	if (toolbarButton(playing ? "Stop" : "Play"))
	{
		ImGui::SetWindowFocus();
		return playing ? EPlayRequest::kStop : EPlayRequest::kPlay;
	}
	if (playing)
	{
		ImGui::SetItemTooltip("Stop play session (Esc)");
	}
	else
	{
		drawGridToolbar();
	}
	return EPlayRequest::kNone;
}


void EditorWorkspace::drawGridToolbar()
{
	const float step_width = std::clamp(ImGui::GetContentRegionAvail().x, 1.0f, 85.0f * dpi_scale_);
	if (ImGui::Checkbox("Show Grid", &show_world_grid_))
	{
		saveLayoutValue(L"ShowWorldGrid", show_world_grid_);
	}
	placeToolbarItem(step_width);
	ImGui::SetNextItemWidth(step_width);
	if (ImGui::Combo("##WorldGridSpacing", &world_grid_step_index_, kGridStepLabels, static_cast<int>(std::size(kGridStepLabels))))
	{
		saveLayoutValue(L"GridSpacingCm", std::lround(kGridSteps[world_grid_step_index_] * 100.f));
	}
	ImGui::SetItemTooltip("Visible grid spacing");
	placeToolbarItem(toolbarCheckboxWidth("Snap to Grid") + ImGui::GetStyle().ItemSpacing.x + step_width);
	if (ImGui::Checkbox("Snap to Grid", &snap_to_grid_))
	{
		saveLayoutValue(L"SnapToGrid", snap_to_grid_);
	}
	placeToolbarItem(step_width);
	ImGui::SetNextItemWidth(step_width);
	if (ImGui::Combo("##GridSnapStep", &grid_snap_step_index_, kGridStepLabels, static_cast<int>(std::size(kGridStepLabels))))
	{
		saveLayoutValue(L"SnapStepCm", std::lround(kGridSteps[grid_snap_step_index_] * 100.f));
	}
	ImGui::SetItemTooltip("Grid snap step");
}


void EditorWorkspace::drawObjectToolbar(bool playing)
{
	const auto draw_button = [this](const char* id, const char* tooltip, EGizmoOperation operation)
	{
		placeToolbarItem(ImGui::GetFrameHeight());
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
	placeToolbarItem(toolbarCheckboxWidth("Light Guides"));
	if (ImGui::Checkbox("Light Guides", &show_light_guides_))
	{
		saveLayoutValue(L"ShowLightGuides", show_light_guides_);
	}
	ImGui::SetItemTooltip("Show point light positions, the selected radius, and the direction of the selected sun.");
	placeToolbarItem(toolbarCheckboxWidth("Shadow Coverage"));
	if (ImGui::Checkbox("Shadow Coverage", &show_shadow_coverage_))
	{
		saveLayoutValue(L"ShowShadowCoverage", show_shadow_coverage_);
	}
	ImGui::SetItemTooltip("Show the shadow map volumes used in the current frame.");
	ImGui::BeginDisabled(selection_.expired() && scene_selection_ != ESceneSelection::kPointLight && scene_selection_ != ESceneSelection::kCamera);
	focus_requested_ = toolbarButton("Focus");
	ImGui::SetItemTooltip("Frame the selected object (F).");
	ImGui::EndDisabled();
	ImGui::EndDisabled();
}


void EditorWorkspace::drawAddSceneObjectMenu(const scene::Scene& scene)
{
	struct SceneObjectItem
	{
		const char* label;
		ESceneSelection kind;
	};
	constexpr SceneObjectItem items[] = {
		{ "Directional Light", ESceneSelection::kDirectionalLight },
		{ "Fog", ESceneSelection::kFog },
		{ "Sky Environment...", ESceneSelection::kEnvironment },
		{ "Camera", ESceneSelection::kCamera },
	};
	for (const SceneObjectItem& item : items)
	{
		if (ImGui::MenuItem(item.label, nullptr, false, !hasSceneObject(scene, item.kind)))
		{
			scene_object_requested_ = item.kind;
		}
	}
}


void EditorWorkspace::placeSceneObject(scene::Scene& scene, const scene::Camera& viewport_camera)
{
	const ESceneSelection kind = std::exchange(scene_object_requested_, ESceneSelection::kNone);
	if (kind == ESceneSelection::kNone || hasSceneObject(scene, kind))
	{
		return;
	}

	gesture_open_ = false;
	switch (kind)
	{
		case ESceneSelection::kDirectionalLight:
		{
			const std::shared_ptr<scene::DirectionalLight> light = std::make_shared<scene::DirectionalLight>();
			scene.getDirectionalLight() = *light;
			scene.setHasDirectionalLight(true);
			recordEdit("Add Directional Light", [light](scene::Scene& target)
				{
					*light = target.getDirectionalLight();
					target.setHasDirectionalLight(false);
				},
				[light](scene::Scene& target)
				{
					target.getDirectionalLight() = *light;
					target.setHasDirectionalLight(true);
				});
			break;
		}
		case ESceneSelection::kFog:
		{
			const std::shared_ptr<scene::FogSettings> fog = std::make_shared<scene::FogSettings>();
			scene.getFog() = *fog;
			scene.setHasFog(true);
			recordEdit("Add Fog", [fog](scene::Scene& target)
				{
					*fog = target.getFog();
					target.setHasFog(false);
				},
				[fog](scene::Scene& target)
				{
					target.getFog() = *fog;
					target.setHasFog(true);
				});
			break;
		}
		case ESceneSelection::kEnvironment:
		{
			if (!chooseSkyEnvironment(scene))
			{
				return;
			}
			break;
		}
		case ESceneSelection::kCamera:
		{
			const scene::Camera previous_camera = scene.getCamera();
			scene::Camera& camera = scene.getCamera();
			camera.setLookAt(viewport_camera.getPosition(), viewport_camera.getTarget(), viewport_camera.getUp());
			camera.setPerspective(viewport_camera.getFovY(), viewport_camera.getAspect(),
				viewport_camera.getNearPlane(), viewport_camera.getFarPlane());
			scene.setHasCamera(true);
			const std::shared_ptr<scene::Camera> placed_camera = std::make_shared<scene::Camera>(camera);
			recordEdit("Add Camera", [previous_camera, placed_camera](scene::Scene& target)
				{
					*placed_camera = target.getCamera();
					target.getCamera() = previous_camera;
					target.setHasCamera(false);
				},
				[placed_camera](scene::Scene& target)
				{
					target.getCamera() = *placed_camera;
					target.setHasCamera(true);
				});
			break;
		}
		default:
			return;
	}
	selectSceneItem(kind);
	reveal_selection_ = true;
}


bool EditorWorkspace::hasSceneObject(const scene::Scene& scene, ESceneSelection kind) const
{
	switch (kind)
	{
		case ESceneSelection::kDirectionalLight: return scene.hasDirectionalLight();
		case ESceneSelection::kPointLight: return selected_light_index_ < scene.getStandalonePointLights().size();
		case ESceneSelection::kAreaLight: return selected_light_index_ < scene.getStandaloneAreaLights().size();
		case ESceneSelection::kEnvironment: return !scene.getEnvironmentPath().empty();
		case ESceneSelection::kFog: return scene.hasFog();
		case ESceneSelection::kCamera: return scene.hasCamera();
		case ESceneSelection::kTerrain: return scene.getTerrain() != nullptr;
		case ESceneSelection::kGroup: return scene.findGroup(selected_group_) != nullptr;
		case ESceneSelection::kLevel: return true;
		case ESceneSelection::kNone: return false;
	}
	return false;
}


bool EditorWorkspace::chooseSkyEnvironment(scene::Scene& scene)
{
	namespace fs = std::filesystem;
	const wchar_t* filter = active_level_path_.extension() == ".bscene" ? L"Boreal HDR (*.btex)\0*.btex\0" : L"HDR environment (*.hdr)\0*.hdr\0";
	const fs::path selected = browseSceneAsset(filter, L"Choose HDR environment");
	if (selected.empty())
	{
		return false;
	}

	environment_error_.clear();
	std::error_code error;
	const fs::path source = fs::canonical(selected, error);
	if (error || asset::loadEnvironmentImage(asset::assetPathText(source)).pixels.empty() ||
		(active_level_path_.extension() == ".bscene" && !asset::inspectEnvironmentAsset(source)))
	{
		environment_error_ = "Could not load the selected HDR environment.";
		return false;
	}

	const fs::path data_root = fs::canonical(data_root_, error);
	if (error)
	{
		environment_error_ = "Could not open the project data folder.";
		return false;
	}

	fs::path destination = source;
	const fs::path relative = source.lexically_relative(data_root);
	if (relative.empty() || *relative.begin() == L"..")
	{
		if (active_level_path_.extension() == ".bscene")
		{
			environment_error_ = "Select an HDR texture inside the project data folder.";
			return false;
		}
		const fs::path environment_directory = fs::weakly_canonical(data_root / L"environments", error);
		const fs::path relative_directory = environment_directory.lexically_relative(data_root);
		if (error || relative_directory.empty() || *relative_directory.begin() == L"..")
		{
			environment_error_ = "The environments folder must be inside the project data folder.";
			return false;
		}
		fs::create_directories(environment_directory, error);
		if (error)
		{
			environment_error_ = "Could not create the project environments folder.";
			return false;
		}

		destination = environment_directory / source.filename();
		for (uint32_t index = 2; fs::exists(destination, error) && !error; ++index)
		{
			destination = environment_directory / (source.stem().wstring() + L"_" + std::to_wstring(index) + source.extension().wstring());
		}
		if (error || !fs::copy_file(source, destination, fs::copy_options::none, error))
		{
			environment_error_ = "Could not copy the HDR environment into the project.";
			return false;
		}
	}

	const std::string relative_path = utility::translateWStringToString(destination.lexically_relative(data_root).generic_wstring());
	const std::string path = utility::translateWStringToString(data_root_.wstring()) + "/" + relative_path;
	const std::string previous_path = scene.getEnvironmentPath();
	if (path != previous_path)
	{
		scene.setEnvironmentPath(path);
		gesture_open_ = false;
		recordEdit("Set Sky Environment",
			[previous_path](scene::Scene& target) { target.setEnvironmentPath(previous_path); },
			[path](scene::Scene& target) { target.setEnvironmentPath(path); });
	}
	return true;
}


void EditorWorkspace::drawOutlinerHeader()
{
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const float font = ImGui::GetFontSize();
	const float width = std::max(1.f, ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize);
	const float minimum = std::min(5.f * font, width * 0.5f);
	const float maximum = width - std::min(3.5f * font, width * 0.5f);
	float split = std::clamp(width * outliner_name_ratio_, minimum, maximum);
	const float grip = kSplitterWidth * dpi_scale_;
	ImGui::SetCursorScreenPos({ origin.x + split - grip * 0.5f, origin.y });
	ImGui::InvisibleButton("Resize Outliner columns", { grip, font });
	split = updateLayoutSplit(L"OutlinerNamePermille", outliner_name_ratio_, outliner_drag_start_,
		ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.f).x, width, minimum, maximum);
	const bool hovered = ImGui::IsItemHovered() || ImGui::IsItemActive();
	if (hovered)
	{
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
	}
	const float x = origin.x + std::round(split);
	outliner_type_x_ = x + 0.5f * font;
	auto* draw = ImGui::GetWindowDrawList();
	const auto color = ImGui::GetColorU32(ImGuiCol_Text, 0.85f);
	draw->AddText(origin, color, "Name");
	draw->AddLine({ x, origin.y }, { x, origin.y + font }, ImGui::GetColorU32(hovered ? ImGuiCol_SeparatorHovered : ImGuiCol_TextDisabled), 2.f);
	draw->AddText({ outliner_type_x_, origin.y }, color, "Type");
}


bool EditorWorkspace::drawOutlinerRow(const char* id, const char* name, const char* type, ImGuiTreeNodeFlags flags, std::string_view parent) const
{
	const std::string_view full(name);
	const bool shorten = !parent.empty() && full.starts_with(parent) && full.size() > parent.size() + 1 && full[parent.size()] == '_';
	const char* label = shorten ? name + parent.size() + 1 : name;
	const float font = ImGui::GetFontSize();
	const float width = ImGui::GetContentRegionAvail().x - ImGui::GetTreeNodeToLabelSpacing();
	const float type_width = ImGui::CalcTextSize(type).x;
	const float label_x = ImGui::GetCursorScreenPos().x + ImGui::GetTreeNodeToLabelSpacing();
	const float name_width = outliner_type_x_ - label_x - font;
	const bool show_type = type_width > 0.f && name_width >= font;
	const float space = show_type ? name_width : width;
	const bool truncate = ImGui::CalcTextSize(label).x > space;
	const char* end = nullptr;
	if (truncate)
		ImGui::GetFont()->CalcTextSizeA(font, std::max(1.f, space - ImGui::CalcTextSize("...").x), 0.f, label, nullptr, &end);

	// The ImGui item owns the entire row, including the type caption and drop target.
	const bool open = ImGui::TreeNodeEx(id, flags | ImGuiTreeNodeFlags_SpanAvailWidth,
		"%.*s%s", end ? static_cast<int>(end - label) : -1, label, truncate ? "..." : "");
	if (show_type && ImGui::IsItemVisible())
	{
		const float y = ImGui::GetItemRectMin().y;
		ImGui::GetWindowDrawList()->AddText({ outliner_type_x_, y }, ImGui::GetColorU32(ImGuiCol_Text, 0.75f), type);
	}
	if (shorten || truncate || !show_type || label_x + width - outliner_type_x_ < type_width) ImGui::SetItemTooltip("%s  (%s)", name, type);
	return open;
}


void EditorWorkspace::drawObjectSidebar(scene::Scene& scene, bool playing)
{
	const float available = ImGui::GetContentRegionAvail().y;
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { 5.f * dpi_scale_, 2.f * dpi_scale_ });
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 6.f * dpi_scale_, 4.f * dpi_scale_ });
	const float grip = kSplitterWidth * dpi_scale_;
	const float height = std::max(2.f, available - grip - 2.f * ImGui::GetStyle().ItemSpacing.y);
	const float minimum = std::min(8.f * ImGui::GetFontSize(), height * 0.5f);
	const float maximum = height - std::min(5.f * ImGui::GetFontSize(), height * 0.5f);
	const float automatic = std::clamp(available - 350.f * dpi_scale_, available * .34f, available * .45f);
	float ratio = outliner_height_ratio_ > 0.f ? outliner_height_ratio_ : std::clamp(automatic, minimum, maximum) / height;
	const float outliner_height = std::floor(std::clamp(height * ratio, minimum, maximum));
	ImGui::BeginChild("Outliner", ImVec2(0.f, outliner_height), ImGuiChildFlags_Borders);
	ImGui::BeginDisabled(playing);
	const bool selected = !selection_.expired() || scene_selection_ != ESceneSelection::kNone;
	const size_t count = scene_selection_ == ESceneSelection::kGroup ? 1 + additional_models_.size() : size_t(selected);
	drawSidebarHeader("Outliner", count ? std::format("{} selected", count) : std::string{});
	ImGui::SetNextItemWidth(-1.f);
	ImGui::InputTextWithHint("##outliner_search", "Search Outliner", outliner_search_.data(), outliner_search_.size());
	drawOutlinerHeader();
	ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, ImGui::GetFontSize());
	ImGui::BeginChild("Hierarchy");
	const auto selected_actor = drawOutliner(scene);
	ImGui::EndChild();
	ImGui::PopStyleVar();
	ImGui::EndDisabled();
	ImGui::EndChild();

	ImGui::InvisibleButton("Resize Outliner and Details", { std::max(1.f, ImGui::GetContentRegionAvail().x), grip });
	const float drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.f).y;
	updateLayoutSplit(L"OutlinerHeightPermille", ratio, outliner_drag_start_, drag, height, minimum, maximum);
	if (ImGui::IsItemActive() || ImGui::IsItemDeactivated())
	{
		outliner_height_ratio_ = ratio;
	}
	const bool hovered = ImGui::IsItemHovered() || ImGui::IsItemActive();
	if (hovered)
	{
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
	}
	const ImVec2 left = ImGui::GetItemRectMin();
	const ImVec2 right = ImGui::GetItemRectMax();
	const float y = std::floor((left.y + right.y) * 0.5f);
	auto* draw = ImGui::GetWindowDrawList();
	draw->AddLine({ left.x, y }, { right.x, y }, ImGui::GetColorU32(hovered ? ImGuiCol_SeparatorHovered : ImGuiCol_Separator));
	const float center = (left.x + right.x) * 0.5f;
	const float handle = ImGui::GetFontSize();
	draw->AddLine({ center - handle, y }, { center + handle, y }, ImGui::GetColorU32(ImGuiCol_TextDisabled), 2.f);

	ImGui::BeginChild("Details", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
	drawSidebarHeader("Details", asset::assetPathText(active_level_path_.stem()));
	ImGui::BeginDisabled(playing);
	if (selected_actor)
	{
		ImGui::PushID(selected_actor.get());
		ImGui::PushID(static_cast<int>(selected_node_index_));
		drawDetails(scene, *selected_actor);
		ImGui::PopID();
		ImGui::PopID();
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
	ImGui::PopStyleVar(2);
	ImGui::EndChild();
}


void EditorWorkspace::chooseModelImport()
{
	import_source_ = browseSceneAsset(L"Model files (*.glb;*.gltf;*.obj;*.fbx)\0*.glb;*.gltf;*.obj;*.fbx\0", L"Import model");
	import_error_.clear();
}


void EditorWorkspace::drawPlacementSidebar(scene::Scene& scene)
{
	ImGui::SeparatorText("Place Objects");
	if (ImGui::Button("Choose Model..."))
	{
		const std::wstring directory = data_root_.wstring();
		const wchar_t* filter = active_level_path_.extension() == ".bscene" ? L"Boreal meshes and models\0*.bmesh;*.bmodel\0" : kModelPickerFilter;
		const std::filesystem::path path = browseSceneAsset(filter, L"Choose a model to place", directory.c_str());
		if (!path.empty())
		{
			loadPlacementModel(scene, path);
		}
	}
	if (placement_model_)
	{
		ImGui::TextWrapped("%s", placement_model_->getName().c_str());
	}
	if (!placement_error_.empty())
	{
		ImGui::TextWrapped("%s", placement_error_.c_str());
	}
	if (placement_model_ && debug_view_ == render::EDebugRenderView::kFinal)
	{
		ImGui::TextWrapped("%s", scene.getTerrain() ? "Click terrain to place the model. Press Esc to finish." :
			"Click a mesh or the ground plane to place the model pivot. Press Esc to finish.");
	}
	else if (placement_model_)
	{
		ImGui::TextWrapped("Switch the viewport to Final to place the model.");
	}
}


bool EditorWorkspace::loadPlacementModel(scene::Scene& scene, const std::filesystem::path& path)
{
	const std::string filename = utility::translateWStringToString(path.stem().wstring());
	if (!_wcsicmp(path.extension().c_str(), L".bmodel"))
	{
		placement_error_ = "Cannot load model or one of its mesh dependencies.";
		const auto id = asset::inspectModelAsset(path);
		if (!id) return false;
		if (!asset_index_ || !asset_index_->registry.find(id->guid))
		{
			placement_error_ = "Refresh the Asset Browser and select a model in this project.";
			return false;
		}
		const auto branch = scene::loadModelBranch(asset_index_->registry, id->guid, scene.getResourceManager());
		if (!branch) return false;
		// Only the viewport ghost is flattened. Lights become active on placement.
		std::vector<scene::MeshSlot> slots;
		for (const auto& actor : branch->getStaticMeshActors())
		{
			for (auto slot : actor->getMeshRenderer().getMeshSlots())
			{
				slot.local_transform = actor->getTransform().toMatrix4x4() * slot.local_transform;
				slot.model_node_index = asset::ModelNode::kNoParent;
				slots.push_back(std::move(slot));
			}
		}
		placement_model_ = std::make_shared<scene::StaticMeshActor>(filename);
		placement_model_->setMeshSlots(std::move(slots));
		placement_asset_ = id->guid;
		placement_preview_visible_ = false;
		placement_waiting_for_cursor_move_ = false;
		placement_error_.clear();
		return true;
	}
	const auto key = prepareEditorModel(scene, data_root_, path, active_level_path_.extension() == ".bscene");
	auto model = key.empty() ? nullptr : scene::SceneLoader::createModelActor(scene.getResourceManager(), key, filename);
	if (!model)
	{
		placement_error_ = "Could not load model: " + utility::translateWStringToString(path.filename().wstring());
		return false;
	}
	placement_asset_ = {};
	placement_model_ = std::move(model);
	placement_preview_visible_ = false;
	placement_waiting_for_cursor_move_ = false;
	placement_error_.clear();
	return true;
}


void EditorWorkspace::updateObjectPlacement(scene::Scene& scene, const scene::Camera& camera, bool viewport_hovered)
{
	placement_preview_visible_ = false;
	if (!placement_model_ || !viewport_hovered || camera_active_ || ImGui::IsMouseDown(ImGuiMouseButton_Right))
	{
		return;
	}
	const ImVec2 minimum(viewport_min_.x, viewport_min_.y);
	const ImVec2 maximum(viewport_max_.x, viewport_max_.y);
	// Placing a mesh changes the next hit even if the cursor has not moved.
	const ImVec2 delta = ImGui::GetIO().MouseDelta;
	if (placement_waiting_for_cursor_move_ && delta.x == 0.f && delta.y == 0.f)
	{
		return;
	}
	const std::optional<math::Vector3> hit = hitPlacementSurface(scene, camera, minimum, maximum);
	if (!hit)
	{
		return;
	}
	placement_waiting_for_cursor_move_ = false;
	placement_model_->setPosition(*hit);
	if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
	{
		placeModel(scene, *hit);
		placement_waiting_for_cursor_move_ = true;
		return;
	}
	placement_preview_visible_ = true;
}


void EditorWorkspace::placeModel(scene::Scene& scene, const math::Vector3& position)
{
	if (placement_asset_.isValid())
	{
		if (!asset_index_) return;
		math::Transform world;
		world.position = position;
		const auto placement = editor::placeModel(asset_index_->registry, placement_asset_, scene, world, placement_error_);
		if (!placement) return;
		gesture_open_ = false;
		recordEdit("Place Model", [placement](scene::Scene& target) { placement->undo(target); },
			[placement](scene::Scene& target) { placement->apply(target); });
		selected_group_ = placement->groups.front().id;
		outliner_.model_roots.insert(selected_group_);
		outliner_.model_families[selected_group_] = placement_asset_;
		reveal_selection_ = true;
		selectSceneItem(ESceneSelection::kGroup);
		outliner_search_.fill(0);
		return;
	}
	const std::shared_ptr<scene::StaticMeshActor> actor = placement_model_->duplicate();
	ASSERT_MSG_RETURN_VOID(actor, "Could not clone the placement model");
	const size_t index = scene.getStaticMeshActors().size();
	actor->setPosition(position);
	scene.addActor(actor);
	gesture_open_ = false;
	recordEdit("Place Model", [this, actor](scene::Scene& target)
		{
			target.removeActor(actor);
			placement_waiting_for_cursor_move_ = false;
			if (selection_.lock() == actor)
			{
				selection_.reset();
				selected_node_index_ = asset::ModelNode::kNoParent;
				reveal_selection_ = false;
			}
		},
		[actor, index](scene::Scene& target) { target.insertStaticMeshActor(actor, index); });
	selectActor(actor);
	outliner_search_.fill('\0');
	reveal_selection_ = true;
	gizmo_operation_ = EGizmoOperation::kMove;
}


void EditorWorkspace::drawFoliageSidebar(scene::Scene& scene)
{
	ImGui::SeparatorText("Grass");
	if (ImGui::Button(active_level_path_.extension() == ".bscene" ? "Choose Grass Mesh..." : "Choose Grass Model..."))
	{
		const std::wstring directory = data_root_.wstring();
		const wchar_t* filter = active_level_path_.extension() == ".bscene" ? kBinaryMeshFilter :
			L"Model files (*.glb;*.gltf;*.obj)\0*.glb;*.gltf;*.obj\0";
		const std::filesystem::path path = browseSceneAsset(filter, L"Choose a grass model", directory.c_str());
		if (!path.empty())
		{
			loadFoliageModel(scene, path);
		}
	}
	const std::shared_ptr<const scene::FoliageLayer>& layer = scene.getFoliage();
	if (layer)
	{
		ImGui::TextWrapped("%s", layer->model_path.c_str());
		ImGui::Text("%zu / %zu instances", layer->instances.size(), static_cast<size_t>(scene::kMaxFoliageInstances));
	}
	if (!foliage_error_.empty())
	{
		ImGui::TextWrapped("%s", foliage_error_.c_str());
	}
	if (!scene.getTerrain())
	{
		ImGui::TextWrapped("Create terrain to paint grass in this level.");
		return;
	}
	if (!layer)
	{
		return;
	}
	if (!layer->model)
	{
		ImGui::TextWrapped("Choose an available grass model to continue painting.");
		return;
	}
	ImGui::SeparatorText("Brush");
	ImGui::Checkbox("Erase", &foliage_brush_.erase);
	ImGui::SliderFloat("Radius", &foliage_brush_.radius, 0.25f, 8.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
	ImGui::BeginDisabled(foliage_brush_.erase);
	ImGui::SliderFloat("Density", &foliage_brush_.density, 0.25f, 16.0f, "%.2f / sq m", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SliderFloat("Scale Variation", &foliage_brush_.scale_variation, 0.0f, 0.75f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::EndDisabled();
	if (debug_view_ != render::EDebugRenderView::kFinal)
	{
		ImGui::TextWrapped("Switch the viewport to Final to paint grass.");
	}
}


bool EditorWorkspace::loadFoliageModel(scene::Scene& scene, const std::filesystem::path& path)
{
	namespace fs = std::filesystem;
	std::error_code error;
	const fs::path root = fs::canonical(data_root_, error);
	const fs::path source = root.empty() ? fs::path{} : fs::canonical(path, error);
	const fs::path relative = source.empty() ? fs::path{} : source.lexically_relative(root);
	if (error || relative.empty() || relative == L"." || *relative.begin() == L"..")
	{
		foliage_error_ = "Choose a grass model inside the project data folder.";
		return false;
	}
	std::string asset_path = asset::assetPathText(relative);
	if (active_level_path_.extension() == ".bscene")
	{
		const auto key = prepareEditorModel(scene, root, source, true);
		if (key.empty())
		{
			foliage_error_ = "Cannot resolve the binary grass model.";
			return false;
		}
		asset_path = asset::assetPathText(asset::assetPath(key).lexically_relative(root));
	}
	const std::shared_ptr<const scene::FoliageLayer>& current = scene.getFoliage();
	if (current && current->model && current->model_path == asset_path)
	{
		foliage_error_.clear();
		return true;
	}
	std::shared_ptr<scene::FoliageLayer> layer = scene::SceneLoader::createFoliageLayer(scene.getResourceManager(),
		utility::translateWStringToString(root.generic_wstring()), asset_path);
	if (!layer)
	{
		foliage_error_ = "Could not load the grass model. Use a mesh with opaque or masked materials.";
		return false;
	}
	if (current)
	{
		layer->instances = current->instances;
	}
	foliage_error_.clear();
	applyFoliageEdit("Set Grass Model", scene, std::move(layer));
	return true;
}


void EditorWorkspace::updateFoliageTool(scene::Scene& scene, const scene::Camera& camera, bool viewport_hovered)
{
	const std::shared_ptr<const scene::Terrain>& terrain = scene.getTerrainSnapshot();
	const std::shared_ptr<const scene::FoliageLayer>& layer = scene.getFoliage();
	if (!terrain || !layer || !layer->model || camera_active_ || ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
		(foliage_stroke_ && (foliage_stroke_->terrain != terrain || foliage_stroke_->layer != layer)))
	{
		foliage_stroke_.reset();
		return;
	}
	const ImVec2 minimum(viewport_min_.x, viewport_min_.y);
	const ImVec2 maximum(viewport_max_.x, viewport_max_.y);
	const std::optional<math::Vector3> hit = viewport_hovered ? hitViewportTerrain(*terrain, camera, minimum, maximum) : std::nullopt;
	if (hit && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
	{
		foliage_stroke_.emplace(FoliageStroke{ terrain, layer, foliage_brush_, {} });
	}
	if (foliage_stroke_)
	{
		FoliageStroke& stroke = *foliage_stroke_;
		if (hit)
		{
			const math::Vector2 point(hit->x, hit->z);
			if (!stroke.connected)
			{
				stroke.segments.push_back({ point, point });
				stroke.connected = true;
			}
			else
			{
				constexpr float kMinSegmentLength = scene::Terrain::kCellSize * 0.5f;
				const math::Vector2 previous = stroke.segments.back().end;
				if ((point - previous).lengthSq() >= kMinSegmentLength * kMinSegmentLength)
				{
					stroke.segments.push_back({ previous, point });
				}
			}
		}
		else
		{
			stroke.connected = false;
		}
		if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
		{
			std::shared_ptr<const scene::FoliageLayer> edited = applyFoliageBrush(*terrain, *layer, stroke.segments, stroke.settings);
			if (edited)
			{
				applyFoliageEdit(stroke.settings.erase ? "Erase Grass" : "Paint Grass", scene, std::move(edited));
			}
			foliage_stroke_.reset();
		}
	}

	if (hit)
	{
		const FoliageBrushSettings& brush = foliage_stroke_ ? foliage_stroke_->settings : foliage_brush_;
		const math::Vector2 point(hit->x, hit->z);
		const ImU32 color = brush.erase ? IM_COL32(255, 179, 94, 255) : IM_COL32(174, 243, 125, 255);
		drawTerrainBrushOutline(*terrain, camera.getViewProjectionMatrix(), point, point, brush.radius, minimum, maximum, 1.5f * dpi_scale_, color);
	}
}


void EditorWorkspace::applyFoliageEdit(const char* label, scene::Scene& scene, std::shared_ptr<const scene::FoliageLayer> layer)
{
	gesture_open_ = false;
	recordEdit(label, [before = scene.getFoliage()](scene::Scene& target) { target.setFoliage(before); },
		[layer](scene::Scene& target) { target.setFoliage(layer); });
	scene.setFoliage(std::move(layer));
}


void EditorWorkspace::drawTerrainSidebar(scene::Scene& scene)
{
	if (!scene.getTerrain())
	{
		ImGui::Combo("Size", &terrain_create_size_, "64 x 64 m\0" "128 x 128 m\0");
	}
	const scene::Terrain::ESize create_size = terrain_create_size_ == 1 ? scene::Terrain::ESize::k128Meters : scene::Terrain::ESize::k64Meters;
	ImGui::BeginDisabled(scene.getTerrain() != nullptr);
	const bool create_requested = ImGui::Button("Create Terrain");
	ImGui::EndDisabled();
	if (create_requested)
	{
		applyTerrainEdit("Create Terrain", scene, std::make_shared<const scene::Terrain>(create_size));
	}

	ImGui::SameLine();
	drawHeightmapImport(scene);
	drawTerrainDimensions(scene.getTerrain() ? scene.getTerrain()->getChunksPerAxis() : scene::Terrain::chunksPerAxis(create_size));
	if (scene.getTerrain())
	{
		ImGui::Separator();
		constexpr const char* kToolNames[] = { "None", "Dig Trench", "Raise", "Lower", "Smooth", "Flatten", "Crater", "Paint Cover" };
		int tool_index = static_cast<int>(terrain_tool_);
		if (ImGui::Combo("Tool", &tool_index, kToolNames, static_cast<int>(std::size(kToolNames))))
		{
			terrain_tool_ = static_cast<ETerrainTool>(tool_index);
			picking_flatten_height_ = false;
		}
		if (terrain_tool_ == ETerrainTool::kDigTrench)
		{
			ImGui::SliderFloat("Width", &trench_width_, scene::Terrain::kMinTrenchWidth, scene::Terrain::kMaxTrenchWidth,
				"%.2f m", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SliderFloat("Depth", &trench_depth_, scene::Terrain::kMinTrenchDepth, scene::Terrain::kMaxTrenchDepth,
				"%.2f m", ImGuiSliderFlags_AlwaysClamp);
			ImGui::TextWrapped("Drag across the terrain. Esc cancels the preview.");
		}
		else if (terrain_tool_ == ETerrainTool::kCrater)
		{
			ImGui::SliderFloat("Radius", &crater_radius_, scene::Terrain::kMinSculptRadius, scene::Terrain::kMaxSculptRadius,
				"%.2f m", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SliderFloat("Depth", &crater_depth_, scene::Terrain::kMinSculptStrength, scene::Terrain::kMaxSculptStrength,
				"%.2f m", ImGuiSliderFlags_AlwaysClamp);
			ImGui::TextWrapped("Click to create a crater.");
		}
		else if (terrain_tool_ == ETerrainTool::kPaintCover)
		{
			ImGui::Combo("Paint", &paint_target_, "Bare Soil\0Grass\0");
			ImGui::SliderFloat("Radius", &paint_radius_, scene::Terrain::kMinSculptRadius, scene::Terrain::kMaxSculptRadius,
				"%.2f m", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SliderInt("Strength", &paint_strength_, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
			ImGui::TextWrapped("Click or drag to paint. Esc cancels the stroke.");
			if (scene.getTerrainCover().asset_path.empty())
			{
				ImGui::TextWrapped("Assign a terrain cover material in the level to see the painted mask.");
			}
		}
		else if (terrain_tool_ != ETerrainTool::kNone)
		{
			ImGui::SliderFloat("Radius", &sculpt_radius_, scene::Terrain::kMinSculptRadius, scene::Terrain::kMaxSculptRadius,
				"%.2f m", ImGuiSliderFlags_AlwaysClamp);
			if (terrain_tool_ == ETerrainTool::kFlatten)
			{
				ImGui::SliderInt("Strength", &flatten_strength_, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
				float target_height = flatten_target_height_;
				if (ImGui::InputFloat("Target Height", &target_height, 0.1f, 1.0f, "%.2f m") && std::isfinite(target_height))
				{
					flatten_target_height_ = target_height;
				}
				if (ImGui::Button(picking_flatten_height_ ? "Cancel Pick##FlattenHeight" : "Pick Height##FlattenHeight"))
				{
					picking_flatten_height_ = !picking_flatten_height_;
					terrain_stroke_.reset();
				}
			}
			else if (terrain_tool_ == ETerrainTool::kSmooth)
			{
				ImGui::SliderInt("Strength", &smooth_strength_, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
				ImGui::SetItemTooltip("Blend toward nearby heights at the brush center.");
			}
			else
			{
				ImGui::SliderFloat("Strength", &sculpt_strength_, scene::Terrain::kMinSculptStrength, scene::Terrain::kMaxSculptStrength,
					"%.2f m", ImGuiSliderFlags_AlwaysClamp);
				ImGui::SetItemTooltip("Height change at the brush center per stroke.");
			}
			ImGui::TextWrapped("%s", picking_flatten_height_ ? "Click the terrain to pick its height. Esc cancels." :
				"Click or drag to sculpt. Esc cancels the stroke.");
		}
		if (ImGui::CollapsingHeader("Material", ImGuiTreeNodeFlags_DefaultOpen)) drawTerrainMaterial(scene);
	}
}


void EditorWorkspace::drawHeightmapImport(scene::Scene& scene)
{
	const std::string popup = "Import Heightmap";
	if (ImGui::Button("Import Heightmap..."))
	{
		std::filesystem::path directory = data_root_ / L"heightmaps";
		std::error_code error;
		if (!std::filesystem::is_directory(directory, error))
		{
			directory = data_root_;
		}
		const std::filesystem::path path = browseSceneAsset(L"16-bit heightmap (*.png)\0*.png\0", L"Choose a 16-bit heightmap", directory.c_str());
		if (!path.empty())
		{
			heightmap_samples_ = readTerrainHeightmap(path);
			heightmap_name_ = utility::translateWStringToString(path.filename().wstring());
			heightmap_error_ = heightmap_samples_.empty() ? "Choose a readable 16-bit grayscale PNG at 257 x 257 or 513 x 513 pixels." : "";
			ImGui::OpenPopup(popup.c_str());
		}
	}

	if (!ImGui::BeginPopupModal(popup.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		return;
	}

	bool close = false;
	ImGui::TextUnformatted(heightmap_name_.c_str());
	if (!heightmap_samples_.empty())
	{
		const scene::Terrain::ESize size = heightmap_samples_.size() == scene::Terrain::kSampleCount ?
			scene::Terrain::ESize::k64Meters : scene::Terrain::ESize::k128Meters;
		const uint32_t side = scene::Terrain::samplesPerAxis(size);
		drawTerrainDimensions(scene::Terrain::chunksPerAxis(size));
		ImGui::InputFloat("Black height (m)", &heightmap_black_, 0.5f, 2.0f, "%.2f");
		ImGui::InputFloat("White height (m)", &heightmap_white_, 0.5f, 2.0f, "%.2f");
		const bool valid_range = std::isfinite(heightmap_black_) && std::isfinite(heightmap_white_) && heightmap_black_ < heightmap_white_;
		ImGui::TextDisabled("Top-down preview. X goes right, Z goes down.");
		constexpr uint32_t kTiles = 48;
		const float scale = 3.0f * dpi_scale_;
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		ImGui::Dummy(ImVec2(kTiles * scale, kTiles * scale));
		ImDrawList& draw = *ImGui::GetWindowDrawList();
		const double elevation_scale = valid_range ? static_cast<double>(heightmap_white_) - heightmap_black_ : 0.0;
		const auto read = [this, side](uint32_t x, uint32_t z)
		{
			return static_cast<double>(heightmap_samples_[z * side + x]) / 65535.0;
		};
		for (uint32_t z = 0; z < kTiles; ++z)
		{
			const uint32_t row = 1 + z * (side - 2) / kTiles;
			for (uint32_t x = 0; x < kTiles; ++x)
			{
				const uint32_t column = 1 + x * (side - 2) / kTiles;
				const double dx = (read(column + 1, row) - read(column - 1, row)) * elevation_scale / (2 * scene::Terrain::kCellSize);
				const double dz = (read(column, row + 1) - read(column, row - 1)) * elevation_scale / (2 * scene::Terrain::kCellSize);
				const double light = (0.8 + 0.35 * dx + 0.48 * dz) / std::hypot(1.0, dx, dz);
				const int tone = static_cast<int>(255 * std::clamp(0.13 + 0.38 * read(column, row) + 0.45 * light, 0.0, 1.0));
				draw.AddRectFilled({ origin.x + x * scale, origin.y + z * scale },
					{ origin.x + (x + 1) * scale, origin.y + (z + 1) * scale }, IM_COL32(tone, tone, tone, 255));
			}
		}
		if (!valid_range)
		{
			ImGui::TextWrapped("Enter a finite black height below the white height.");
		}
		ImGui::BeginDisabled(!valid_range);
		const bool import = ImGui::Button("Import");
		ImGui::EndDisabled();
		if (import)
		{
			std::vector<float> heights;
			heights.reserve(heightmap_samples_.size());
			for (uint16_t value : heightmap_samples_)
			{
				heights.push_back(std::lerp(heightmap_black_, heightmap_white_, value / 65535.0f));
			}
			const std::shared_ptr<const scene::Terrain>& before = scene.getTerrainSnapshot();
			const std::shared_ptr<const scene::Terrain> flat = before ? nullptr : std::make_shared<const scene::Terrain>(size);
			if (std::shared_ptr<const scene::Terrain> edited = (before ? before : flat)->replaceHeights(heights))
			{
				applyTerrainEdit("Import Heightmap", scene, std::move(edited));
			}
			else if (flat)
			{
				applyTerrainEdit("Import Heightmap", scene, flat);
			}
			close = true;
		}
		ImGui::SameLine();
	}
	else
	{
		ImGui::TextWrapped("%s", heightmap_error_.c_str());
	}

	if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || close)
	{
		heightmap_samples_.clear();
		heightmap_error_.clear();
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndPopup();
}


void EditorWorkspace::applyTerrainEdit(const char* label, scene::Scene& scene, std::shared_ptr<const scene::Terrain> terrain)
{
	recordEdit(label, [before = scene.getTerrainSnapshot()](scene::Scene& target) { target.setTerrain(before); },
		[terrain](scene::Scene& target) { target.setTerrain(terrain); });
	scene.setTerrain(std::move(terrain));
}


void EditorWorkspace::drawTerrainMaterial(scene::Scene& scene)
{
	if (ImGui::Button("Choose Material..."))
	{
		namespace fs = std::filesystem;
		const bool binary = active_level_path_.extension() == ".bscene";
		const wchar_t* filter = binary ? L"Boreal material (*.bmat)\0*.bmat\0" : L"glTF material (*.gltf;*.glb)\0*.gltf;*.glb\0";
		const fs::path selected = browseSceneAsset(filter, L"Choose terrain material");
		if (!selected.empty())
		{
			std::error_code error;
			const fs::path root = fs::canonical(data_root_, error);
			const fs::path source = root.empty() ? fs::path{} : fs::canonical(selected, error);
			const fs::path relative = source.empty() ? fs::path{} : source.lexically_relative(root);
			if (error || relative.empty() || relative == L"." || *relative.begin() == L"..")
			{
				terrain_material_error_ = "Choose a material inside the project data folder.";
			}
			else
			{
				scene::TerrainMaterial material = scene.getTerrainMaterial();
				if (binary)
				{
					const auto product = asset::readMaterialAsset(source);
					asset::AssetRegistry registry;
					if (!product || !registry.scan(root, asset::EScanMode::kReadOnly, false) ||
						!prepareTerrainMaterial(registry, product->id, scene, material))
					{
						terrain_material_error_ = "Choose an opaque metallic-roughness material with valid texture references.";
					}
					else applyTerrainMaterial(scene, material);
				}
				else
				{
					material.asset_path = asset::assetPathText(source);
					applyTerrainMaterial(scene, material);
				}
			}
		}
	}

	if (!scene.getTerrainMaterial().asset_path.empty())
	{
		ImGui::SameLine();
		if (ImGui::Button("Clear Material"))
		{
			applyTerrainMaterial(scene, {});
		}
	}

	const scene::TerrainMaterial& current = scene.getTerrainMaterial();
	if (current.asset_path.empty())
	{
		ImGui::TextDisabled("Default ground");
	}
	else
	{
		std::filesystem::path display_path = asset::assetPath(current.asset_path);
		if (asset_index_ && active_level_path_.extension() == ".bscene")
		{
			const auto& products = asset_index_->registry.materialProducts();
			const auto product = products.find(scene::terrainMaterialProductId(display_path));
			if (product != products.end()) display_path = product->second;
		}
		ImGui::TextWrapped("%s", asset::assetPathText(display_path.filename()).c_str());
		ImGui::SetItemTooltip("%s", asset::assetPathText(display_path).c_str());

		std::array<char, 32> tile_text{};
		std::format_to_n(tile_text.data(), tile_text.size() - 1, "{:.2f}", current.tile_size_meters);
		if (ImGui::InputText("Tile Size (m)", tile_text.data(), tile_text.size(),
			ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_AutoSelectAll))
		{
			const std::string_view input(tile_text.data());
			float tile_size = 0.0f;
			const std::from_chars_result parsed = std::from_chars(input.data(), input.data() + input.size(), tile_size);
			if (parsed.ec == std::errc{} && parsed.ptr == input.data() + input.size() &&
				tile_size >= scene::TerrainMaterial::kMinTileSize && tile_size <= scene::TerrainMaterial::kMaxTileSize)
			{
				scene::TerrainMaterial material = current;
				material.tile_size_meters = tile_size;
				applyTerrainMaterial(scene, material);
			}
			else
			{
				terrain_material_error_ = std::format("Enter a tile size between {} and {} m.",
					scene::TerrainMaterial::kMinTileSize, scene::TerrainMaterial::kMaxTileSize);
			}
		}
	}

	if (!terrain_material_error_.empty())
	{
		ImGui::TextWrapped("%s", terrain_material_error_.c_str());
	}
}


void EditorWorkspace::applyTerrainMaterial(scene::Scene& scene, const scene::TerrainMaterial& material)
{
	const scene::TerrainMaterial before = scene.getTerrainMaterial();
	terrain_material_error_.clear();
	if (material == before)
	{
		return;
	}
	if (!scene.setTerrainMaterial(material))
	{
		terrain_material_error_ = "Could not load the selected opaque PBR material.";
		return;
	}

	recordEdit("Set Terrain Material", [before](scene::Scene& target) { target.setTerrainMaterial(before, true); },
		[material](scene::Scene& target) { target.setTerrainMaterial(material, true); });
}


void EditorWorkspace::updateTerrainTool(scene::Scene& scene, const scene::Camera& camera, bool viewport_hovered)
{
	const std::shared_ptr<const scene::Terrain>& terrain = scene.getTerrainSnapshot();
	if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
	{
		terrain_stroke_.reset();
		picking_flatten_height_ = false;
		return;
	}
	if (camera_active_ || ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
		(terrain_stroke_ && (terrain_stroke_->terrain != terrain || terrain_stroke_->tool != terrain_tool_)))
	{
		terrain_stroke_.reset();
		return;
	}

	const bool trench = terrain_tool_ == ETerrainTool::kDigTrench;
	const bool paint = terrain_tool_ == ETerrainTool::kPaintCover;
	const bool mouse_down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
	const bool mouse_released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
	const ImVec2 minimum(viewport_min_.x, viewport_min_.y);
	const ImVec2 maximum(viewport_max_.x, viewport_max_.y);
	const std::optional<math::Vector3> hit = viewport_hovered ? hitViewportTerrain(*terrain, camera, minimum, maximum) : std::nullopt;
	if (!hit && !(paint && terrain_stroke_ && mouse_released))
	{
		if (!(trench || paint) || !mouse_down)
		{
			terrain_stroke_.reset();
		}
		return;
	}

	const bool brush_clicked = ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
	const math::Matrix4x4& view_projection = camera.getViewProjectionMatrix();
	if (picking_flatten_height_)
	{
		drawTerrainHeightGuide(view_projection, *hit, hit->y, 0.0f, minimum, maximum, dpi_scale_);
		if (brush_clicked)
		{
			flatten_target_height_ = hit->y;
			picking_flatten_height_ = false;
		}
		return;
	}

	const math::Vector2 point = hit ? math::Vector2(hit->x, hit->z) : terrain_stroke_->points.back();
	if (terrain_tool_ == ETerrainTool::kCrater)
	{
		drawTerrainBrushOutline(*terrain, view_projection, point, point, crater_radius_, minimum, maximum, 1.5f * dpi_scale_);
		if (brush_clicked)
		{
			if (std::shared_ptr<const scene::Terrain> edited = terrain->crater(point, crater_radius_, crater_depth_))
			{
				applyTerrainEdit("Create Crater", scene, std::move(edited));
			}
		}
		return;
	}

	const float active_radius = paint ? paint_radius_ : (trench ? trench_width_ * 0.5f : sculpt_radius_);
	constexpr uint8_t kBareSoil = 255;
	const uint8_t target_exposure = paint_target_ == 0 ? kBareSoil : 0;
	if (brush_clicked && hit)
	{
		float strength = trench ? trench_depth_ : sculpt_strength_;
		if (terrain_tool_ == ETerrainTool::kSmooth)
		{
			strength = static_cast<float>(smooth_strength_) * 0.01f;
		}
		else if (terrain_tool_ == ETerrainTool::kFlatten)
		{
			strength = static_cast<float>(flatten_strength_) * 0.01f;
		}
		else if (paint)
		{
			strength = static_cast<float>(paint_strength_) * 0.01f;
		}
		terrain_stroke_ = TerrainStroke{ terrain, terrain_tool_, { point }, active_radius, strength, flatten_target_height_, target_exposure };
	}
	if (terrain_stroke_ && mouse_released)
	{
		TerrainStroke stroke = std::move(*terrain_stroke_);
		terrain_stroke_.reset();
		std::shared_ptr<const scene::Terrain> edited;
		const char* label;
		if (trench)
		{
			label = "Dig Trench";
			edited = stroke.terrain->digTrench(stroke.points.front(), point, 2.0f * stroke.radius, stroke.strength);
		}
		else
		{
			if (stroke.points.back() != point)
			{
				stroke.points.push_back(point);
			}
			if (stroke.tool == ETerrainTool::kSmooth)
			{
				label = "Smooth Terrain";
				edited = stroke.terrain->smooth(stroke.points, stroke.radius, stroke.strength);
			}
			else if (stroke.tool == ETerrainTool::kFlatten)
			{
				label = "Flatten Terrain";
				edited = stroke.terrain->flatten(stroke.points, stroke.radius, stroke.strength, stroke.target_height);
			}
			else if (paint)
			{
				label = "Paint Terrain Cover";
				edited = stroke.terrain->paintCover(stroke.points, stroke.radius, stroke.strength, stroke.target_exposure);
			}
			else
			{
				const bool raise = stroke.tool == ETerrainTool::kRaise;
				label = raise ? "Raise Terrain" : "Lower Terrain";
				edited = stroke.terrain->sculpt(stroke.points, stroke.radius, raise ? stroke.strength : -stroke.strength);
			}
		}
		if (edited)
		{
			applyTerrainEdit(label, scene, std::move(edited));
		}
		return;
	}
	if (!mouse_down)
	{
		terrain_stroke_.reset();
	}
	constexpr float kStrokePointSpacing = scene::Terrain::kCellSize * 0.5f;
	if (terrain_stroke_ && !trench && (point - terrain_stroke_->points.back()).lengthSq() >= kStrokePointSpacing * kStrokePointSpacing)
	{
		terrain_stroke_->points.push_back(point);
	}
	const math::Vector2 start = terrain_stroke_ && trench ? terrain_stroke_->points.front() : point;
	const float radius = terrain_stroke_ ? terrain_stroke_->radius : active_radius;
	if (paint)
	{
		const uint8_t exposure = terrain_stroke_ ? terrain_stroke_->target_exposure : target_exposure;
		const ImU32 color = exposure == kBareSoil ? IM_COL32(255, 181, 112, 255) : IM_COL32(151, 239, 116, 255);
		drawTerrainBrushOutline(*terrain, view_projection, start, point, radius, minimum, maximum, 1.5f * dpi_scale_, color);
	}
	else
	{
		drawTerrainBrushOutline(*terrain, view_projection, start, point, radius, minimum, maximum, 1.5f * dpi_scale_);
	}
	if (terrain_tool_ == ETerrainTool::kFlatten)
	{
		const float target_height = terrain_stroke_ ? terrain_stroke_->target_height : flatten_target_height_;
		drawTerrainHeightGuide(view_projection, *hit, target_height, radius * scene::Terrain::kFlattenCoreFraction, minimum, maximum, dpi_scale_);
	}
}


bool EditorWorkspace::drawGizmo(scene::Scene& scene, scene::StaticMeshActor* actor, const scene::Camera& camera)
{
	const auto* group = actor ? nullptr : scene.findGroup(selected_group_);
	if (!actor && !group) return false;
	const ImVec2 image_min = ImGui::GetItemRectMin();
	const ImVec2 image_max = ImGui::GetItemRectMax();
	ImDrawList& draw_list = *ImGui::GetWindowDrawList();
	draw_list.PushClipRect(image_min, image_max, true);
	ImGuizmo::SetDrawlist(&draw_list);
	ImGuizmo::SetRect(image_min.x, image_min.y, image_max.x - image_min.x, image_max.y - image_min.y);
	ImGuizmo::PushID(actor ? static_cast<const void*>(actor) : static_cast<const void*>(group));

	math::Transform transform = actor ? actor->getTransform() : group->world;
	math::Transform gizmo_transform = transform;
	const auto bounds = group && outliner_.model_roots.contains(group->id) ? modelBounds(scene) : math::AABB{};
	if (bounds.isValid()) gizmo_transform.position = bounds.center();
	const auto center_offset = gizmo_transform.position - transform.position;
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
	// Grid handles constrain world axes. Keep that constraint when snapping.
	const bool local_axes = local_space_ && (actor ? actor->getParentId() : group->parent_id).isValid() &&
		!(snap_to_grid_ && operation == ImGuizmo::TRANSLATE);
	const ImGuizmo::MODE mode = operation == ImGuizmo::SCALE || local_axes ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
	const float grid_step = snap_to_grid_ ? kGridSteps[grid_snap_step_index_] : 0.0f;
	const bool changed = manipulateGizmo(camera, operation, mode, matrix, grid_step);
	const bool active = ImGuizmo::IsUsing() || ImGuizmo::IsOver();
	ImGuizmo::PopID();
	draw_list.PopClipRect();

	if (changed)
	{
		const math::Transform before = transform;
		switch (gizmo_operation_)
		{
		case EGizmoOperation::kMove:
			transform.position = math::Vector3{ matrix.at(0, 3), matrix.at(1, 3), matrix.at(2, 3) } - center_offset;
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
		if (actor)
		{
			actor->setTransform(transform);
			recordActorTransform(before, transform, true);
		}
		else
		{
			if (operation == ImGuizmo::SCALE)
			{
				float uniform = before.scale.x;
				for (float axis : { transform.scale.x, transform.scale.y, transform.scale.z })
				{
					if (std::abs(axis - before.scale.x) > std::abs(uniform - before.scale.x)) uniform = axis;
				}
				transform.scale = { uniform, uniform, uniform };
			}
			if (bounds.isValid() && operation != ImGuizmo::TRANSLATE)
			{
				const auto local_center = before.rotation.conjugate().rotateVector(center_offset) / before.scale.x;
				transform.position = bounds.center() - transform.transformDirection(local_center);
			}
			transformSelection(scene, before, transform, true);
		}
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
	const float grid_step = snap_to_grid_ ? kGridSteps[grid_snap_step_index_] : 0.0f;
	const ImGuizmo::MODE mode = operation == ImGuizmo::TRANSLATE ? ImGuizmo::WORLD : ImGuizmo::LOCAL;
	const bool changed = manipulateGizmo(camera, operation, mode, gizmo, grid_step);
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


bool EditorWorkspace::drawLightGuides(scene::Scene& scene, const scene::Camera& camera, bool interactive)
{
	auto& draw = *ImGui::GetWindowDrawList();
	const auto minimum = ImGui::GetItemRectMin();
	const auto maximum = ImGui::GetItemRectMax();
	const auto& vp = camera.getViewProjectionMatrix();
	const float scale = dpi_scale_;
	const auto actor = selection_.lock();
	const auto points = scene.getPointLights();
	const auto areas = scene.getAreaLights();
	size_t selected_point = SIZE_MAX;
	bool picked = false;
	auto marker = [&](const auto& light, size_t index, ESceneSelection kind)
	{
		const bool selected = (scene_selection_ == kind && selected_light_index_ == index) ||
			(actor && actor->getObjectId() == light.identity.object_id && selected_component_ == light.identity.component_id);
		if (selected && kind == ESceneSelection::kPointLight) selected_point = index;
		ImVec2 p;
		if (!projectViewportPosition(vp, light.position, minimum, maximum, p)) return;
		const auto color = ImGui::ColorConvertFloat4ToU32({ light.color.x, light.color.y, light.color.z, light.enabled ? 1.f : .45f });
		const auto mouse = ImGui::GetMousePos();
		const float dx = mouse.x - p.x, dy = mouse.y - p.y;
		if (!picked && interactive && dx * dx + dy * dy <= 81.f * scale * scale && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			const auto& actors = scene.getStaticMeshActors();
			const auto owner = std::find_if(actors.begin(), actors.end(), [&](const auto& item)
			{
				return item->getObjectId() == light.identity.object_id;
			});
			if (owner == actors.end()) selectSceneItem(kind, index);
			else
			{
				selectActor(*owner);
				selected_component_ = light.identity.component_id;
			}
			gizmo_operation_ = EGizmoOperation::kMove;
			reveal_selection_ = true;
			outliner_search_.fill(0);
			picked = true;
		}
		if (!selected)
		{
			draw.AddCircleFilled(p, 5.f * scale, IM_COL32(22, 22, 22, 225));
			draw.AddCircleFilled(p, 4.f * scale, color);
			return;
		}
		const auto gold = IM_COL32(255, 211, 100, 255);
		const ImVec2 bulb(p.x, p.y - 5.f * scale);
		draw.AddCircleFilled(bulb, 9.f * scale, IM_COL32(25, 25, 28, 245));
		draw.AddCircleFilled(bulb, 7.f * scale, color);
		draw.AddCircle(bulb, 7.f * scale, gold, 24, 2.f * scale);
		for (int row = 0; row < 3; ++row)
		{
			const float y = p.y + (4 + 3 * row) * scale;
			draw.AddLine({ p.x - (4 - row) * scale, y }, { p.x + (4 - row) * scale, y }, gold, 2.f * scale);
		}
	};
	for (size_t i = 0; i < points.size(); ++i) marker(points[i], i, ESceneSelection::kPointLight);
	for (size_t i = 0; i < areas.size(); ++i) marker(areas[i], i, ESceneSelection::kAreaLight);
	if (selected_point != SIZE_MAX) render::drawPointLightGuides(draw, scene, vp, minimum, maximum, scale, selected_point, true, false);
	return picked;
}


bool EditorWorkspace::drawPositionGizmo(scene::Scene& scene, const scene::Camera& camera)
{
	const auto move = [&](math::Vector3 position, auto apply)
	{
		const ImVec2 minimum = ImGui::GetItemRectMin();
		const ImVec2 maximum = ImGui::GetItemRectMax();
		ImDrawList& draw_list = *ImGui::GetWindowDrawList();
		draw_list.PushClipRect(minimum, maximum, true);
		ImGuizmo::SetDrawlist(&draw_list);
		ImGuizmo::SetRect(minimum.x, minimum.y, maximum.x - minimum.x, maximum.y - minimum.y);
		ImGuizmo::PushID(static_cast<int>(selected_light_index_));
		math::Matrix4x4 matrix = math::Matrix4x4::identity();
		matrix.at(0, 3) = position.x;
		matrix.at(1, 3) = position.y;
		matrix.at(2, 3) = position.z;
		const float grid_step = snap_to_grid_ ? kGridSteps[grid_snap_step_index_] : 0.0f;
		const bool changed = manipulateGizmo(camera, ImGuizmo::TRANSLATE, ImGuizmo::WORLD, matrix, grid_step);
		const bool active = ImGuizmo::IsUsing() || ImGuizmo::IsOver();
		ImGuizmo::PopID();
		draw_list.PopClipRect();
		const math::Vector3 after(matrix.at(0, 3), matrix.at(1, 3), matrix.at(2, 3));
		if (changed && position != after && isFinite({ after.x, after.y, after.z })) apply(after);
		return active;
	};
	if (scene_selection_ == ESceneSelection::kCamera && scene.hasCamera())
	{
		const auto before = scene.getCamera();
		return move(before.getPosition(), [&](const auto& position)
		{
			auto after = before;
			after.setLookAt(position, before.getTarget() + (position - before.getPosition()), before.getUp());
			scene.getCamera() = after;
			recordEdit("Move Camera", [before](scene::Scene& target) { target.getCamera() = before; },
				[after](scene::Scene& target) { target.getCamera() = after; }, canMergeTransform(true));
		});
	}
	const auto light_gizmo = [&](auto light)
	{
		return move(light.position, [&](const auto& position)
		{
			const auto before = light;
			light.position = position;
			if (scene.updateLight(light))
				recordEdit("Move Light", [before](scene::Scene& target) { target.updateLight(before); },
					[light](scene::Scene& target) { target.updateLight(light); }, canMergeTransform(true));
		});
	};
	if (scene_selection_ == ESceneSelection::kPointLight)
	{
		const auto lights = scene.getStandalonePointLights();
		return selected_light_index_ < lights.size() && light_gizmo(lights[selected_light_index_]);
	}
	if (scene_selection_ == ESceneSelection::kAreaLight)
	{
		const auto lights = scene.getStandaloneAreaLights();
		return selected_light_index_ < lights.size() && light_gizmo(lights[selected_light_index_]);
	}
	if (const auto actor = selection_.lock(); actor && selected_component_.isValid())
	{
		if (auto* point = actor->getComponent<scene::PointLightComponent>(); point && point->getComponentId() == selected_component_)
			return light_gizmo(point->getWorldLight());
		if (auto* area = actor->getComponent<scene::AreaLightComponent>(); area && area->getComponentId() == selected_component_)
			return light_gizmo(area->getWorldLight());
	}
	return false;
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


bool EditorWorkspace::drawCameraGuide(const scene::Camera& scene_camera, const scene::Camera& viewport_camera, bool interactive)
{
	const ImVec2 minimum(viewport_min_.x, viewport_min_.y);
	const ImVec2 maximum(viewport_max_.x, viewport_max_.y);
	const math::Matrix4x4& view_projection = viewport_camera.getViewProjectionMatrix();
	const math::Vector3& position = scene_camera.getPosition();
	ImVec2 center;
	if (!projectViewportPosition(view_projection, position, minimum, maximum, center))
	{
		return false;
	}

	const float size = 8.0f * dpi_scale_;
	const ImVec2 mouse = ImGui::GetMousePos();
	const bool hovered = interactive && std::abs(mouse.x - center.x) <= 1.8f * size && std::abs(mouse.y - center.y) <= size;
	const bool clicked = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
	if (clicked)
	{
		selectSceneItem(ESceneSelection::kCamera);
		outliner_search_.fill('\0');
		reveal_selection_ = true;
	}
	const bool selected = scene_selection_ == ESceneSelection::kCamera;
	const ImU32 color = selected || hovered ? IM_COL32(166, 228, 255, 255) : IM_COL32(111, 186, 221, 225);
	ImDrawList& draw_list = *ImGui::GetWindowDrawList();
	draw_list.PushClipRect(minimum, maximum, true);
	if (selected)
	{
		const math::Matrix4x4& view = scene_camera.getViewMatrix();
		const math::Vector3 right(view.m00, view.m01, view.m02);
		const math::Vector3 up(view.m10, view.m11, view.m12);
		const math::Vector3 forward(view.m20, view.m21, view.m22);
		const float distance = std::clamp((position - viewport_camera.getPosition()).length() * 0.2f, 0.2f, 10.0f);
		const math::Vector3 film_center = position + forward * distance;
		const float half_height = std::tan(scene_camera.getFovY() * 0.5f) * distance;
		const math::Vector3 horizontal = right * (half_height * scene_camera.getAspect());
		const math::Vector3 vertical = up * half_height;
		const math::Vector3 corners[] = { film_center - horizontal + vertical, film_center + horizontal + vertical,
			film_center + horizontal - vertical, film_center - horizontal - vertical };
		const auto draw_segment = [&](const math::Vector3& start, const math::Vector3& end)
		{
			ImVec2 screen_start;
			ImVec2 screen_end;
			if (projectViewportSegment(view_projection, start, end, minimum, maximum, screen_start, screen_end))
			{
				draw_list.AddLine(screen_start, screen_end, IM_COL32(166, 228, 255, 160), dpi_scale_);
			}
		};
		for (size_t index = 0; index < std::size(corners); ++index)
		{
			draw_segment(position, corners[index]);
			draw_segment(corners[index], corners[(index + 1) % std::size(corners)]);
		}
	}
	const ImVec2 body_min(center.x - size, center.y - 0.65f * size);
	const ImVec2 body_max(center.x + size, center.y + 0.65f * size);
	draw_list.AddRectFilled(body_min, body_max, IM_COL32(27, 45, 54, 245), 2.0f * dpi_scale_);
	draw_list.AddRect(body_min, body_max, color, 2.0f * dpi_scale_, 0, 1.5f * dpi_scale_);
	draw_list.AddTriangleFilled(ImVec2(body_max.x, center.y), ImVec2(center.x + 1.7f * size, body_min.y),
		ImVec2(center.x + 1.7f * size, body_max.y), color);
	draw_list.PopClipRect();
	if (hovered)
	{
		ImGui::SetTooltip("Camera");
	}
	return clicked;
}


std::shared_ptr<scene::StaticMeshActor> EditorWorkspace::drawOutliner(scene::Scene& scene)
{
	const bool searching = outliner_search_[0] != '\0';
	const std::vector<std::shared_ptr<scene::StaticMeshActor>>& actors = scene.getStaticMeshActors();
	std::shared_ptr<scene::StaticMeshActor> selected_actor = selection_.lock();
	if (std::find(actors.begin(), actors.end(), selected_actor) == actors.end())
	{
		selected_actor.reset();
		selection_.reset();
		selected_node_index_ = asset::ModelNode::kNoParent;
	}

	const bool binary = active_level_path_.extension() == ".bscene";
	const bool can_remove = selected_actor && !selected_component_.isValid() && selected_node_index_ == asset::ModelNode::kNoParent;
	bool create_group = false;
	bool place_model = false;
	bool add_mesh = false;
	bool import_scene = false;
	bool remove = selected_actor && remove_actor_.lock() == selected_actor;
	remove_actor_.reset();
	if (ImGui::BeginPopupContextWindow("Outliner actions", ImGuiPopupFlags_MouseButtonRight))
	{
		if (binary) place_model = ImGui::MenuItem("Add Model...");
		add_mesh = ImGui::MenuItem(binary ? "Add Mesh..." : "Add Model...");
		if (!binary) import_scene = ImGui::MenuItem("Add Model with Camera and Light...");
		if (ImGui::BeginMenu("Add Object"))
		{
			drawAddSceneObjectMenu(scene);
			ImGui::EndMenu();
		}
		ImGui::BeginDisabled(scene.getPointLights().size() >= scene::kMaxPointLights);
		if (ImGui::MenuItem("Add Point Light"))
		{
			const scene::Camera& camera = scene.getCamera();
			const math::Vector3 forward = math::normalize(camera.getTarget() - camera.getPosition());
			const size_t index = scene.getStandalonePointLights().size();
			const std::shared_ptr<scene::PointLight> placed = std::make_shared<scene::PointLight>();
			placed->position = camera.getPosition() + forward * 2.0f;
			scene.insertLight(*placed);
			gesture_open_ = false;
			recordEdit("Add Point Light", [placed](scene::Scene& target) { target.removeLight(placed->identity); },
				[placed](scene::Scene& target) { target.insertLight(*placed); });
			selectSceneItem(ESceneSelection::kPointLight, index);
		}
		ImGui::EndDisabled();
		if (ImGui::MenuItem("Add Area Light"))
		{
			const scene::Camera& camera = scene.getCamera();
			const math::Vector3 forward = math::normalize(camera.getTarget() - camera.getPosition());
			const size_t index = scene.getStandaloneAreaLights().size();
			const std::shared_ptr<scene::AreaLight> placed = std::make_shared<scene::AreaLight>();
			placed->position = camera.getPosition() + forward * 2.0f;
			scene.insertLight(*placed);
			gesture_open_ = false;
			recordEdit("Add Area Light", [placed](scene::Scene& target) { target.removeLight(placed->identity); },
				[placed](scene::Scene& target) { target.insertLight(*placed); });
			selectSceneItem(ESceneSelection::kAreaLight, index);
		}
		ImGui::Separator();
		create_group = ImGui::MenuItem("New Transform Group");
		if (ImGui::MenuItem("New Folder")) requestFolderDialog(0, false);
		if (scene_selection_ == ESceneSelection::kGroup && outliner_.model_roots.contains(selected_group_))
		{
			if (ImGui::MenuItem("Model Actions...")) model_menu_ = true;
		}
		else remove = ImGui::MenuItem("Remove Selected", nullptr, false, can_remove);
		ImGui::EndPopup();
	}
	if (create_group)
	{
		group_name_.fill(0);
		ImGui::OpenPopup("Create Transform Group");
	}
	if (ImGui::BeginPopup("Create Transform Group"))
	{
		ImGui::InputText("Name", group_name_.data(), group_name_.size());
		ImGui::BeginDisabled(!group_name_[0]);
		if (ImGui::Button("Create"))
		{
			const auto id = asset::Guid::generate();
			if (id)
			{
				const scene::TransformGroup group{ *id, group_name_.data(), {}, {} };
				if (scene.addGroup(group))
				{
					gesture_open_ = false;
					recordEdit("Create Group", [group](scene::Scene& target) { target.removeEmptyGroup(group.id); },
						[group](scene::Scene& target) { target.addGroup(group); });
					selected_group_ = group.id;
					selectSceneItem(ESceneSelection::kGroup);
					ImGui::CloseCurrentPopup();
				}
			}
		}
		ImGui::EndDisabled();
		ImGui::EndPopup();
	}
	if (!environment_error_.empty())
	{
		ImGui::TextWrapped("%s", environment_error_.c_str());
	}

	if (active_level_path_.extension() == ".bscene")
	{
		if (place_model)
		{
			const auto path = browseSceneAsset(L"Boreal model (*.bmodel)\0*.bmodel\0", L"Place model", data_root_.c_str());
			if (!path.empty())
			{
				if (!asset_index_)
				{
					auto index = std::make_shared<AssetFileIndex>();
					index->scan(data_root_, asset::EScanMode::kReadOnly);
					asset_index_ = std::move(index);
				}
				if (loadPlacementModel(scene, path))
				{
					place_objects_active_ = true;
					debug_view_ = render::EDebugRenderView::kFinal;
					isolate_selected_mesh_ = false;
					gesture_open_ = false;
					model_error_.clear();
				}
				else model_error_ = placement_error_;
			}
		}
	}
	if (add_mesh || import_scene)
	{
		const wchar_t* filter = active_level_path_.extension() == ".bscene" ? kBinaryMeshFilter : kModelPickerFilter;
		const std::filesystem::path path = browseSceneAsset(filter, L"Add model to scene");
		if (!path.empty())
		{
			const std::string filename = utility::translateWStringToString(path.filename().wstring());
			const scene::Camera previous_camera = scene.getCamera();
			const scene::DirectionalLight previous_light = scene.getDirectionalLight();
			const bool had_camera = scene.hasCamera();
			const bool had_light = scene.hasDirectionalLight();
			const scene::EModelImportMode mode = import_scene
				? scene::EModelImportMode::kIncludeCameraAndLight : scene::EModelImportMode::kModelOnly;
			const auto key = prepareEditorModel(scene, data_root_, path, active_level_path_.extension() == ".bscene");
			scene::ModelImportResult imported;
			if (!key.empty()) imported = scene::SceneLoader::addModel(scene, key, asset::assetPathText(path.stem()), mode);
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
					[selected_actor, previous_camera, previous_light, has_camera, has_light, had_camera, had_light](scene::Scene& target)
					{
						target.removeActor(selected_actor);
						if (has_camera)
						{
							target.getCamera() = previous_camera;
							target.setHasCamera(had_camera);
						}
						if (has_light)
						{
							target.getDirectionalLight() = previous_light;
							target.setHasDirectionalLight(had_light);
						}
					},
					[selected_actor, index, imported_camera, imported_light, has_camera, has_light](scene::Scene& target)
					{
						target.insertStaticMeshActor(selected_actor, index);
						if (has_camera)
						{
							target.getCamera() = imported_camera;
							target.setHasCamera(true);
						}
						if (has_light)
						{
							target.getDirectionalLight() = imported_light;
							target.setHasDirectionalLight(true);
						}
					});
			}
			else
			{
				model_error_ = "Could not load model: " + filename;
			}
		}
	}

	if (remove && can_remove)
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
	if (!model_error_.empty())
	{
		ImGui::TextWrapped("%s", model_error_.c_str());
	}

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
	const bool level_open = drawOutlinerRow("##level", scene.getName().c_str(), "Scene", level_flags);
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
	if (scene.hasCamera() && matchesOutlinerSearch("Camera", outliner_search_.data()))
	{
		drawSceneItem("Camera", ESceneSelection::kCamera, 0, scene.getCamera().getType() == scene::ECameraType::kFps ? "FPS" : "Base");
	}
	if (scene.getTerrain() && matchesOutlinerSearch("Terrain", outliner_search_.data()))
	{
		drawSceneItem("Terrain", ESceneSelection::kTerrain, 0, std::format("{:.0f} m", scene.getTerrain()->getSizeMeters()).c_str());
	}
	ImGui::Separator();
	if (searching || reveal_selection_)
	{
		ImGui::SetNextItemOpen(true, ImGuiCond_Always);
	}

	const bool models_open = ImGui::TreeNodeEx("Models", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth);
	acceptActorDrop(0);
	if (models_open)
	{
		drawGroups(scene);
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
	else if (scene_selection_ == ESceneSelection::kGroup)
	{
		bounds = modelBounds(scene);
	}
	else if (scene_selection_ == ESceneSelection::kPointLight && selected_light_index_ < scene.getStandalonePointLights().size())
	{
		const auto light = scene.getStandalonePointLights()[selected_light_index_];
		const float radius = std::max(light.radius, 0.1f);
		bounds = math::AABB::fromCenterExtent(light.position, { radius, radius, radius });
	}
	else if (scene_selection_ == ESceneSelection::kCamera && scene.hasCamera())
	{
		bounds = math::AABB::fromCenterExtent(scene.getCamera().getPosition(), { 0.75f, 0.75f, 0.75f });
	}

	if (bounds.isValid())
	{
		const math::Vector3 forward = math::normalize(camera.getTarget() - camera.getPosition());
		const float vertical_half_fov = camera.getFovY() * 0.5f;
		const float horizontal_half_fov = std::atan(std::tan(vertical_half_fov) * camera.getAspect());
		const bool use_diagonal = actor || scene_selection_ == ESceneSelection::kGroup;
		const float radius = std::max(use_diagonal ? bounds.extent().length() : bounds.extent().x, 0.1f);
		const float distance = std::max(radius * 1.1f / std::sin(std::min(vertical_half_fov, horizontal_half_fov)),
			radius + camera.getNearPlane());
		const math::Vector3 center = bounds.center();
		if (std::isfinite(distance))
		{
			camera.setLookAt(center - forward * distance, center, camera.getUp());
		}
	}
}


void EditorWorkspace::drawGroups(scene::Scene& scene)
{

	if (scene.getGroups().empty()) return;
	const std::string_view query(outliner_search_.data());
	const auto points = scene.getStandalonePointLights();
	const auto areas = scene.getStandaloneAreaLights();
	struct Branch
	{
		std::vector<const scene::TransformGroup*> children;
		std::vector<std::shared_ptr<scene::StaticMeshActor>> actors;
		std::vector<size_t> points;
		std::vector<size_t> areas;
		bool visible = false;
		bool reveal = false;
	};
	std::map<asset::Guid, Branch> tree;
	for (const auto& group : scene.getGroups()) tree[group.parent_id].children.push_back(&group);
	for (const auto& actor : scene.getStaticMeshActors())
	{
		if (actor->getParentId().isValid()) tree[actor->getParentId()].actors.push_back(actor);
	}
	for (size_t i = 0; i < points.size(); ++i) tree[points[i].parent_id].points.push_back(i);
	for (size_t i = 0; i < areas.size(); ++i) tree[areas[i].parent_id].areas.push_back(i);

	const auto selected_actor = selection_.lock();
	const auto mark = [&](auto& self, asset::Guid id, bool show_all) -> void
	{
		auto& branch = tree[id];
		branch.visible = show_all;
		for (const auto* group : branch.children)
		{
			self(self, group->id, show_all || matchesOutlinerSearch(group->name, query));
			branch.visible |= tree[group->id].visible;
			if (reveal_selection_ && isGroupSelected(group->id))
				branch.reveal = true;
			branch.reveal |= tree[group->id].reveal;
		}
		if (!show_all)
		{
			std::erase_if(branch.actors, [&](const auto& actor) { return !matchesActor(*actor, query); });
			std::erase_if(branch.points, [&](size_t i) { return !matchesOutlinerSearch("Point Light " + std::to_string(i + 1), query); });
			std::erase_if(branch.areas, [&](size_t i) { return !matchesOutlinerSearch("Area Light " + std::to_string(i + 1), query); });
		}
		branch.visible |= !branch.actors.empty() || !branch.points.empty() || !branch.areas.empty();
		if (reveal_selection_ && std::find(branch.actors.begin(), branch.actors.end(), selected_actor) != branch.actors.end())
			branch.reveal = true;
	};
	mark(mark, {}, matchesOutlinerSearch("Models", query));

	const auto draw = [&](auto& self, asset::Guid parent) -> void
	{
		const auto& children = tree.at(parent).children;
		std::set<asset::Guid> shown;
		for (const auto* group : children)
		{
			const auto& branch = tree.at(group->id);
			if (!branch.visible) continue;
			const bool model = outliner_.model_roots.contains(group->id);
			const auto family = outliner_.model_families.find(group->id);
			if (family != outliner_.model_families.end())
			{
				if (!shown.insert(family->second).second) continue;
				std::vector<const scene::TransformGroup*> members;
				for (const auto* candidate : children)
				{
					const auto other = outliner_.model_families.find(candidate->id);
					if (other != outliner_.model_families.end() && other->second == family->second) members.push_back(candidate);
				}
				if (members.size() > 1)
				{
					ImGui::PushID(family->second.toString().c_str());
					const auto* record = asset_index_ ? asset_index_->registry.find(family->second) : nullptr;
					const auto label = record ? asset::assetPathText(record->relative_path.stem()) : members.front()->name;
					const auto selected = [this](const scene::TransformGroup* item) { return item->id == selected_group_; };
					if (!query.empty() || (reveal_selection_ && std::ranges::any_of(members, selected)))
						ImGui::SetNextItemOpen(true);
					if (drawOutlinerRow("##family", label.c_str(), std::format("x{}", members.size()).c_str(), 0))
					{
						for (size_t i = 0; i < members.size(); ++i)
						{
							const auto* item = members[i];
							if (!tree.at(item->id).visible) continue;
							const bool active = isGroupSelected(item->id);
							ImGui::PushID(item->id.toString().c_str());
							drawOutlinerRow("##instance", item->name.c_str(), std::format("#{}", i + 1).c_str(),
								kOutlinerLeaf | (active ? ImGuiTreeNodeFlags_Selected : 0));
							if (ImGui::IsItemClicked())
							{
								selectGroup(item->id, ImGui::GetIO().KeyCtrl);
							}
							if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) selectGroup(item->id, false);
							if (item->id == selected_group_ && active && reveal_selection_) { ImGui::SetScrollHereY(); reveal_selection_ = false; }
							ImGui::PopID();
						}
						ImGui::TreePop();
					}
					ImGui::PopID();
					continue;
				}
			}
			const bool selected = isGroupSelected(group->id);
			ImGui::PushID(group->id.toString().c_str());
			if (!query.empty() || branch.reveal) ImGui::SetNextItemOpen(true);
			const auto flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth |
				(selected ? ImGuiTreeNodeFlags_Selected : 0);
			const bool leaf = branch.children.empty() && branch.actors.empty() && branch.points.empty() && branch.areas.empty();
			const bool open = drawOutlinerRow("##pivot", group->name.c_str(), model ? "Model" : "Group",
				flags | (leaf ? kOutlinerLeaf : 0));
			if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) selectGroup(group->id, false);
			if (selected && selected_group_ == group->id && reveal_selection_)
			{
				ImGui::SetScrollHereY();
				reveal_selection_ = false;
			}
			if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
			{
				gesture_open_ = false;
				selectGroup(group->id, ImGui::GetIO().KeyCtrl);
			}
			if (open && !leaf)
			{
				self(self, group->id);
				for (const auto& actor : branch.actors) drawOutlinerActor(actor, {}, group->name);
				for (size_t i : branch.points)
					drawSceneItem(("Point Light " + std::to_string(i + 1)).c_str(), ESceneSelection::kPointLight, i);
				for (size_t i : branch.areas)
					drawSceneItem(("Area Light " + std::to_string(i + 1)).c_str(), ESceneSelection::kAreaLight, i);
				ImGui::TreePop();
			}
			ImGui::PopID();
		}
	};
	draw(draw, {});
}


void EditorWorkspace::drawParent(scene::Scene& scene, asset::Guid child, asset::Guid parent)
{
	const auto* current = scene.findGroup(parent);
	if (scene.getGroups().empty()) return;
	if (ImGui::BeginCombo("Parent", current ? current->name.c_str() : "World"))
	{
		const auto choose = [&](asset::Guid next, const char* name)
		{
			ImGui::PushID(next.toString().c_str());
			if (ImGui::Selectable(name, next == parent) && next != parent && scene.setParent(child, next))
			{
				gesture_open_ = false;
				recordEdit("Change Parent", [child, parent](scene::Scene& target) { target.setParent(child, parent); },
					[child, next](scene::Scene& target) { target.setParent(child, next); });
			}
			ImGui::PopID();
		};
		choose({}, "World");
		for (const auto& group : scene.getGroups())
		{
			auto* node = &group;
			while (node && node->id != child) node = scene.findGroup(node->parent_id);
			if (!node) choose(group.id, group.name.c_str());
		}
		ImGui::EndCombo();
	}
}


bool EditorWorkspace::drawTransformSpace(asset::Guid parent)
{
	if (!parent.isValid()) return false;
	if (ImGui::RadioButton("Local", local_space_)) local_space_ = true;
	ImGui::SameLine();
	if (ImGui::RadioButton("World", !local_space_)) local_space_ = false;
	return local_space_;
}


void EditorWorkspace::drawLightingFolder(scene::Scene& scene)
{
	const std::string_view query(outliner_search_.data());
	const bool show_all = matchesOutlinerSearch("Lighting", query);
	const bool show_directional = scene.hasDirectionalLight() && (show_all || matchesOutlinerSearch("Directional Light", query));
	const bool show_sky = !scene.getEnvironmentPath().empty() && (show_all || matchesOutlinerSearch("Sky Environment", query));
	const bool show_fog = scene.hasFog() && (show_all || matchesOutlinerSearch("Fog", query));
	auto lights = scene.getStandalonePointLights();
	auto area_lights = scene.getStandaloneAreaLights();
	const auto find_visible_lights = [&](const char* prefix, size_t count)
	{
		std::vector<size_t> visible;
		for (size_t index = 0; index < count; ++index)
		{
			const std::string label = prefix + std::to_string(index + 1);
			if (show_all || matchesOutlinerSearch(label, query))
			{
				visible.push_back(index);
			}
		}
		return visible;
	};
	const std::vector<size_t> visible_lights = find_visible_lights("Point Light ", lights.size());
	const std::vector<size_t> visible_area_lights = find_visible_lights("Area Light ", area_lights.size());
	if (!show_all && !show_directional && !show_sky && !show_fog && visible_lights.empty() && visible_area_lights.empty())
	{
		return;
	}
	ImGui::Separator();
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
		drawSceneItem("Directional Light", ESceneSelection::kDirectionalLight, 0, scene.getDirectionalLight().enabled ? "Sun" : "Off");
	}
	if (show_sky)
	{
		drawSceneItem("Sky Environment", ESceneSelection::kEnvironment, 0, "HDR");
	}
	if (show_fog)
	{
		drawSceneItem("Fog", ESceneSelection::kFog, 0, "Atmosphere");
	}
	for (const size_t index : visible_lights)
	{
		if (lights[index].parent_id.isValid()) continue;
		const std::string label = "Point Light " + std::to_string(index + 1);
		drawSceneItem(label.c_str(), ESceneSelection::kPointLight, index);
	}
	for (const size_t index : visible_area_lights)
	{
		if (area_lights[index].parent_id.isValid()) continue;
		const std::string label = "Area Light " + std::to_string(index + 1);
		drawSceneItem(label.c_str(), ESceneSelection::kAreaLight, index);
	}
	ImGui::TreePop();
}


void EditorWorkspace::drawSceneItem(const char* label, ESceneSelection kind, size_t index, const char* type)
{
	const bool indexed = kind == ESceneSelection::kPointLight || kind == ESceneSelection::kAreaLight;
	const bool selected = scene_selection_ == kind && (!indexed || selected_light_index_ == index);
	drawOutlinerRow(label, label, type, kOutlinerLeaf | (selected ? ImGuiTreeNodeFlags_Selected : 0));
	if (selected && reveal_selection_)
	{
		ImGui::SetScrollHereY();
		reveal_selection_ = false;
	}
	if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
	{
		selectSceneItem(kind, index);
	}
}


void EditorWorkspace::selectSceneItem(ESceneSelection kind, size_t index)
{
	additional_models_.clear();
	gesture_open_ = false;
	selected_component_ = {};
	selection_.reset();
	selected_node_index_ = asset::ModelNode::kNoParent;
	scene_selection_ = kind;
	selected_light_index_ = index;
	if (kind == ESceneSelection::kDirectionalLight)
	{
		gizmo_operation_ = EGizmoOperation::kRotate;
	}
	else if (kind == ESceneSelection::kPointLight || kind == ESceneSelection::kAreaLight || kind == ESceneSelection::kCamera)
	{
		gizmo_operation_ = EGizmoOperation::kMove;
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
		const bool open = drawOutlinerRow("##folder", folder.label.c_str(), "Folder", 0);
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
		if (actor_folder == folder_id && !actor->getParentId().isValid())
		{
			if (show_all || matchesActor(*actor, query))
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


void EditorWorkspace::drawOutlinerActor(const std::shared_ptr<scene::StaticMeshActor>& actor,
	std::span<const uint8_t> visible_nodes, std::string_view parent_name)
{
	ImGui::PushID(actor.get());
	const std::vector<asset::ModelNode>& nodes = actor->getModelNodes();
	ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
	if (!selected_component_.isValid() && actor == selection_.lock() && selected_node_index_ == asset::ModelNode::kNoParent)
	{
		flags |= ImGuiTreeNodeFlags_Selected;
	}
	const bool reveal_actor = reveal_selection_ && actor == selection_.lock();
	if ((outliner_search_[0] != '\0' || reveal_actor) && !nodes.empty())
	{
		ImGui::SetNextItemOpen(true, ImGuiCond_Always);
	}
	const bool open = drawOutlinerRow("##actor", actor->getName().c_str(), "Mesh", flags, parent_name);
	if (reveal_actor && selected_node_index_ == asset::ModelNode::kNoParent)
	{
		ImGui::SetScrollHereY();
		reveal_selection_ = false;
	}
	if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
	{
		selectActor(actor);
	}
	if (!actor->getParentId().isValid() && ImGui::BeginDragDropSource())
	{
		const scene::StaticMeshActor* source = actor.get();
		ImGui::SetDragDropPayload("BOREAL_OUTLINER_ACTOR", &source, sizeof(source), ImGuiCond_Once);
		ImGui::TextUnformatted(actor->getName().c_str());
		ImGui::EndDragDropSource();
	}
	if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) selectActor(actor);
	if (!actor->getParentId().isValid() && ImGui::BeginPopupContextItem("Actor actions"))
	{
		if (ImGui::MenuItem("Remove Selected")) remove_actor_ = actor;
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
	if (open)
	{
		const auto component = [&](const scene::ActorComponent* item, const char* name)
		{
			if (!item) return;
			const auto id = item->getComponentId();
			ImGui::PushID(id.toString().c_str());
			const bool active = selected_component_ == id && actor == selection_.lock();
			drawOutlinerRow("##component", name, "Component", kOutlinerLeaf | (active ? ImGuiTreeNodeFlags_Selected : 0));
			if (ImGui::IsItemClicked())
			{
				selectActor(actor);
				selected_component_ = id;
				gizmo_operation_ = EGizmoOperation::kMove;
			}
			ImGui::PopID();
		};
		component(&actor->getMeshRenderer(), "Mesh Renderer");
		component(actor->getComponent<scene::PointLightComponent>(), "Point Light");
		component(actor->getComponent<scene::AreaLightComponent>(), "Area Light");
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
	const bool open = drawOutlinerRow("##node", node.name.empty() ? "Unnamed node" : node.name.c_str(), "Node", flags);
	if (reveal_node && selected_node_index_ == node_index)
	{
		ImGui::SetScrollHereY();
		reveal_selection_ = false;
	}
	if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
	{
		selected_component_ = {};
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
	selected_component_ = {};
	selection_ = actor;
	scene_selection_ = ESceneSelection::kNone;
	selected_node_index_ = asset::ModelNode::kNoParent;
	displayed_rotation_ = actor->getTransform().rotation;
	rotation_degrees_ = translateRotationToEulerDegrees(displayed_rotation_.toMatrix4x4());
}


bool EditorWorkspace::drawDetailsSection(const char* label, bool expanded)
{
	ImGui::Spacing();
	ImGui::Separator();
	return ImGui::TreeNodeEx(label, (expanded ? ImGuiTreeNodeFlags_DefaultOpen : 0) | ImGuiTreeNodeFlags_SpanAvailWidth |
		ImGuiTreeNodeFlags_NoTreePushOnOpen);
}


void EditorWorkspace::drawMobility(scene::StaticMeshActor& actor)
{
	const uint32_t node_index = selected_node_index_;
	const bool inherited = node_index != asset::ModelNode::kNoParent &&
		actor.getEffectiveMobility(actor.getModelNodes()[node_index].parent_index) == scene::EMobility::kMovable;
	const scene::EMobility previous = actor.getMobility(node_index);
	int mobility = inherited || previous == scene::EMobility::kMovable ? 1 : 0;
	ImGui::BeginDisabled(inherited);
	if (ImGui::Combo("Mobility", &mobility, "Static\0Movable\0"))
	{
		const auto target = selection_.lock();
		const auto next = mobility == 1 ? scene::EMobility::kMovable : scene::EMobility::kStatic;
		if (target)
		{
			target->setMobility(next, node_index);
			recordEdit("Change Mobility",
				[target, previous, node_index](scene::Scene&) { target->setMobility(previous, node_index); },
				[target, next, node_index](scene::Scene&) { target->setMobility(next, node_index); });
		}
	}
	ImGui::EndDisabled();
	if (inherited)
	{
		ImGui::TextDisabled("Movable inherited from parent");
	}
	else
	{
		ImGui::SetItemTooltip("Movable prepares local BLAS for this object and its children in Compressed Wide BLAS/TLAS. "
			"Changing mobility rebuilds the hierarchy.");
	}
}


void EditorWorkspace::drawDetails(scene::Scene& scene, scene::StaticMeshActor& actor)
{
	if (selected_node_index_ != asset::ModelNode::kNoParent)
	{
		const auto& node = actor.getModelNodes()[selected_node_index_];
		ImGui::TextDisabled("%s  /  Model Node", actor.getName().c_str());
		ImGui::TextWrapped("%s", node.name.empty() ? "Unnamed node" : node.name.c_str());
		if (drawDetailsSection("Local Transform"))
		{
			const auto before = actor.getModelNodeTransform(selected_node_index_);
			auto pose = before;
			ImGui::BeginDisabled(!actor.usesModelNodeTransforms());
			if (drawTransformFields(pose.position, pose.rotation_offset_degrees, pose.scale_multiplier, true))
			{
				actor.setModelNodeTransform(selected_node_index_, pose);
				recordNodeTransform(before, pose, false);
			}
			ImGui::EndDisabled();
			ImGui::TextDisabled("Rotation and scale are relative to import.");
		}
		if (drawDetailsSection("Rendering", false)) drawMobility(actor);
		if (drawDetailsSection("Import Data", false))
		{
			ImGui::Text("Meshes  %zu", node.mesh_indices.size());
			ImGui::TextDisabled("Original local matrix");
			const auto& matrix = node.local_transform;
			for (uint32_t i = 0; i < 4; ++i)
				ImGui::Text("%8.3f %8.3f %8.3f %8.3f", matrix[i][0], matrix[i][1], matrix[i][2], matrix[i][3]);
		}
		return;
	}

	const auto target = selection_.lock();
	const auto* parent = scene.findGroup(actor.getParentId());
	const bool child = parent != nullptr;
	if (!child || selected_component_.isValid() || actor.getComponent<scene::PointLightComponent>() ||
		actor.getComponent<scene::AreaLightComponent>())
	{
		ModelPlacement branch;
		branch.meshes.push_back(target);
		if (drawComponentTree(scene, branch, actor.getName().c_str(), selected_component_)) return;
	}
	else
	{
		ImGui::TextDisabled("%s  /  Mesh", parent->name.c_str());
		const std::string_view name = actor.getName();
		const size_t prefix = parent->name.size();
		const bool repeated = name.starts_with(parent->name) && name.size() > prefix + 1 && name[prefix] == '_';
		ImGui::TextWrapped("%s", actor.getName().c_str() + (repeated ? prefix + 1 : 0));
		ImGui::SetItemTooltip("%s", actor.getName().c_str());
		drawMeshBindings(scene, target);
	}
	if (drawDetailsSection("Transform"))
	{
		const bool local = drawTransformSpace(actor.getParentId());
		const auto before = actor.getTransform();
		auto pose = local ? scene.getLocalTransform(actor.getParentId(), before) : before;
		if (pose.rotation != displayed_rotation_)
		{
			rotation_degrees_ = translateRotationToEulerDegrees(pose.rotation.toMatrix4x4());
			displayed_rotation_ = pose.rotation;
		}
		const auto angles = rotation_degrees_;
		if (drawTransformFields(pose.position, rotation_degrees_, pose.scale))
		{
			if (rotation_degrees_ != angles)
			{
				const auto& r = rotation_degrees_;
				pose.rotation = math::Quaternion::fromEuler(math::radians(r.x), math::radians(r.y), math::radians(r.z));
				displayed_rotation_ = pose.rotation;
			}
			actor.setTransform(local ? scene.getWorldTransform(actor.getParentId(), pose) : pose);
			recordActorTransform(before, actor.getTransform(), false);
		}
	}
	if (drawDetailsSection("Rendering", false)) drawMobility(actor);
	if (!drawDetailsSection("Hierarchy", false)) return;
	drawParent(scene, actor.getObjectId(), actor.getParentId());
	const auto add = [&](auto light)
	{
		light.position = {};
		if (const auto* component = actor.addLight(light))
		{
			const auto id = component->getLocalLight().identity;
			gesture_open_ = false;
			recordEdit("Add Light Component", [id](scene::Scene& target) { target.removeLight(id); },
				[id, light](scene::Scene& target)
				{
					if (auto* owner = target.findActor(id.object_id)) owner->addLight(light);
				});
		}
	};
	if (ImGui::Button("Add Component")) ImGui::OpenPopup("Components");
	if (ImGui::BeginPopup("Components"))
	{
		if (ImGui::MenuItem("Point Light", nullptr, false, !actor.getComponent<scene::PointLightComponent>() &&
			scene.getPointLights().size() < scene::kMaxPointLights)) add(scene::PointLight{});
		if (ImGui::MenuItem("Area Light", nullptr, false, !actor.getComponent<scene::AreaLightComponent>())) add(scene::AreaLight{});
		ImGui::EndPopup();
	}
}

template<class Light>
void EditorWorkspace::drawLightProperties(scene::Scene& scene, Light light, bool attached)
{
	constexpr bool point = std::is_same_v<Light, scene::PointLight>;
	const auto id = light.identity;
	ImGui::PushID(id.component_id.toString().c_str());
	ImGui::TextUnformatted(point ? "Point Light" : "Area Light");
	if constexpr (!point) ImGui::TextDisabled("Rendering pending");

	auto before = light;
	const auto apply = [attached](scene::Scene& target, const Light& value)
	{
		if (!attached)
		{
			target.updateLight(value);
			return;
		}
		auto* owner = target.findActor(value.identity.object_id);
		if (!owner) return;
		auto* component = owner->getComponent<scene::LightComponent<Light>>();
		if (component && component->getComponentId() == value.identity.component_id) component->setLocalLight(value);
	};
	const auto edit = [&](bool changed, AxisEdit axis = {})
	{
		if (!changed) return;
		const uint32_t item = axis.id ? axis.id : ImGui::GetItemID();
		const bool merge = gesture_open_ && !gesture_gizmo_ && item && inspector_edit_item_ == item &&
			!(axis.id ? axis.activated : ImGui::IsItemActivated());
		apply(scene, light);
		recordEdit(point ? "Edit Point Light" : "Edit Area Light",
			[apply, before](scene::Scene& target) { apply(target, before); },
			[apply, light](scene::Scene& target) { apply(target, light); }, merge);
		before = light;
		inspector_edit_item_ = item;
		gesture_open_ = axis.id ? axis.active : ImGui::IsItemActive();
		gesture_gizmo_ = false;
	};
	if (drawDetailsSection(attached ? "Local Transform" : "Transform"))
	{
		const bool local = !attached && drawTransformSpace(light.parent_id);
		const auto parent = local ? light.parent_id : asset::Guid{};
		if (beginTransformTable())
		{
			AxisEdit axis;
			math::Transform pose;
			pose.position = light.position;
			if (local) pose = scene.getLocalTransform(parent, pose);
			if (drawAxisRow("Position", pose.position, .05f, attached ? "Offset from owner" : "Position in scene units", &axis))
			{
				light.position = local ? scene.getWorldTransform(parent, pose).position : pose.position;
				edit(true, axis);
			}
			if constexpr (!point)
			{
				auto angles = light.rotation_degrees;
				const auto orientation = [&]
				{
					math::Transform result;
					result.rotation = math::Quaternion::fromEuler(math::radians(angles.x), math::radians(angles.y), math::radians(angles.z));
					return result;
				};
				if (local) angles = translateRotationToEulerDegrees(scene.getLocalTransform(parent, orientation()).rotation.toMatrix4x4());
				if (drawAxisRow("Rotation", angles, .5f, "Rotation in degrees", &axis))
				{
					light.rotation_degrees = local ?
						translateRotationToEulerDegrees(scene.getWorldTransform(parent, orientation()).rotation.toMatrix4x4()) : angles;
					edit(true, axis);
				}
			}
			ImGui::EndTable();
		}
	}
	if (drawDetailsSection("Light"))
	{
		edit(ImGui::Checkbox("Enabled", &light.enabled));
		edit(ImGui::DragFloat("Intensity", &light.intensity, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp));
		float color[] = { light.color.x, light.color.y, light.color.z };
		if (ImGui::ColorEdit3("Color", color) && isFinite(color))
		{
			light.color = { color[0], color[1], color[2] };
			edit(true);
		}
		if constexpr (point)
			edit(ImGui::DragFloat("Radius", &light.radius, 0.05f, 0.01f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp));
		else
		{
			edit(ImGui::DragFloat("Width (m)", &light.width, 0.05f, 0.01f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp));
			edit(ImGui::DragFloat("Height (m)", &light.height, 0.05f, 0.01f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp));
		}
	}
	if constexpr (point)
	{
		if (drawDetailsSection("Shadows", false))
		{
			edit(ImGui::Checkbox("Cast shadows", &light.casts_shadows));
			if (light.casts_shadows)
				edit(ImGui::DragFloat("Source radius", &light.source_radius, .01f, 0.f, 1000.f, "%.2f m", ImGuiSliderFlags_AlwaysClamp));
		}
	}
	if (!drawDetailsSection("Hierarchy", false))
	{
		ImGui::PopID();
		return;
	}
	if (!attached)
	{
		drawParent(scene, id.object_id, light.parent_id);
		if (const auto* owner = scene.findActor(id.object_id)) light.parent_id = owner->getParentId();
	}
	if (ImGui::Button(point ? "Remove Point Light" : "Remove Area Light") && scene.removeLight(id))
	{
		const size_t index = selected_light_index_;
		if (!attached) scene_selection_ = ESceneSelection::kNone;
		gesture_open_ = false;
		recordEdit("Remove Light", [attached, light, index](scene::Scene& target)
			{
				if (!attached) target.insertLight(light, index);
				else if (auto* owner = target.findActor(light.identity.object_id)) owner->addLight(light);
			},
			[id](scene::Scene& target) { target.removeLight(id); });
	}
	ImGui::PopID();
}


template void EditorWorkspace::drawLightProperties(scene::Scene&, scene::PointLight, bool);
template void EditorWorkspace::drawLightProperties(scene::Scene&, scene::AreaLight, bool);


void EditorWorkspace::drawComponentTransform(scene::Scene& scene, const std::shared_ptr<scene::StaticMeshActor>& actor)
{
	const auto parent = actor->getParentId();
	const auto before = actor->getTransform();
	auto pose = parent.isValid() ? scene.getLocalTransform(parent, before) : before;
	auto angles = translateRotationToEulerDegrees(pose.rotation.toMatrix4x4());
	const auto previous_angles = angles;
	if (!drawTransformFields(pose.position, angles, pose.scale)) return;
	if (angles != previous_angles)
		pose.rotation = math::Quaternion::fromEuler(math::radians(angles.x), math::radians(angles.y), math::radians(angles.z));
	const auto after = parent.isValid() ? scene.getWorldTransform(parent, pose) : pose;
	actor->setTransform(after);
	recordEdit("Transform Component", [actor, before](scene::Scene&) { actor->setTransform(before); },
		[actor, after](scene::Scene&) { actor->setTransform(after); }, canMergeTransform(false));
}


void EditorWorkspace::drawSceneDetails(scene::Scene& scene)
{
	ImGui::PushID(static_cast<int>(scene_selection_));
	switch (scene_selection_)
	{
	case ESceneSelection::kGroup:
	{
		const auto id = selected_group_;
		const auto* group = scene.findGroup(id);
		if (!group) break;
		const bool single = additional_models_.empty();
		const auto branch = single && outliner_.model_roots.contains(id) ? captureModel(scene, id, false) : nullptr;
		if (branch && !branch->groups.empty())
		{
			if (drawModelProperties(*branch, scene)) break;
		}
		else if (single)
		{
			ImGui::TextDisabled("Transform Group");
			ImGui::TextWrapped("%s", group->name.c_str());
		}
		else ImGui::Text("%zu models selected", additional_models_.size() + 1);
		if (drawDetailsSection("Transform"))
		{
			const bool local = single && drawTransformSpace(group->parent_id);
			const auto before = group->world;
			auto pose = local ? scene.getLocalTransform(group->parent_id, before) : before;
			auto angles = translateRotationToEulerDegrees(pose.rotation.toMatrix4x4());
			bool changed = false;
			if (beginTransformTable())
			{
				changed = drawAxisRow("Position", pose.position, .02f, "Position in scene units");
				if (drawAxisRow("Rotation", angles, .25f, "Rotation in degrees"))
				{
					pose.rotation = math::Quaternion::fromEuler(math::radians(angles.x), math::radians(angles.y), math::radians(angles.z));
					changed = true;
				}
				ImGui::EndTable();
			}
			if (ImGui::DragFloat("Uniform scale", &pose.scale.x, 0.01f, 0.001f, 1000.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp))
			{
				pose.scale.z = pose.scale.y = pose.scale.x;
				changed = true;
			}
			if (changed)
			{
				const auto after = local ? scene.getWorldTransform(group->parent_id, pose) : pose;
				transformSelection(scene, before, after, false);
			}
		}
		if (!single) break;
		if (branch) drawModelRendering(scene, *branch);
		if (!drawDetailsSection("Hierarchy", false)) break;
		drawParent(scene, id, group->parent_id);
		if (active_level_path_.extension() == ".bscene" && ImGui::Button("Save as Model..."))
		{
			model_save_error_.clear();
			model_name_.fill(0);
			if (group->name.size() < model_name_.size()) std::copy(group->name.begin(), group->name.end(), model_name_.begin());
			ImGui::OpenPopup("Save Model");
		}
		if (ImGui::BeginPopup("Save Model"))
		{
			ImGui::TextWrapped("Asset Browser folder: %s", asset::assetPathText(data_root_ / asset_folder_).c_str());
			ImGui::InputText("Name", model_name_.data(), model_name_.size());
			if (ImGui::Button("Save .bmodel"))
			{
				const auto name = asset::assetPath(std::string(model_name_.data()) + ".bmodel");
				if (!model_name_[0] || name.has_parent_path()) model_save_error_ = "Enter a file name without a path.";
				else if (saveModel(data_root_, asset_folder_ / name, scene, id, model_save_error_))
				{
					asset_refresh_pending_ = true;
					ImGui::CloseCurrentPopup();
				}
			}
			if (!model_save_error_.empty()) ImGui::TextWrapped("%s", model_save_error_.c_str());
			ImGui::EndPopup();
		}
		if (ImGui::Button("Remove Empty Group"))
		{
			const auto removed = *group;
			if (scene.removeEmptyGroup(id))
			{
				gesture_open_ = false;
				recordEdit("Remove Group", [removed](scene::Scene& target) { target.addGroup(removed); },
					[id](scene::Scene& target) { target.removeEmptyGroup(id); });
				scene_selection_ = ESceneSelection::kNone;
			}
		}
		ImGui::SetItemTooltip("Detach all children before deleting this group.");
		break;
	}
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
		if (drawDetailsSection("Transform") && beginTransformTable())
		{
			auto direction = light.direction_to_light;
			if (drawAxisRow("Direction", direction, .01f, "World direction to the light") && direction.dot(direction) > .000001f)
			{
				light.direction_to_light = direction;
				scene_modified_ = true;
			}
			ImGui::EndTable();
		}
		if (drawDetailsSection("Light"))
		{
			scene_modified_ |= ImGui::Checkbox("Enabled", &light.enabled);
			const bool previous_sun_disk = scene.showsSunDisk();
			bool show_sun_disk = previous_sun_disk;
			if (ImGui::Checkbox("Show sun disk", &show_sun_disk))
			{
				scene.setShowSunDisk(show_sun_disk);
				recordEdit("Toggle Sun Disk",
					[previous_sun_disk](scene::Scene& target) { target.setShowSunDisk(previous_sun_disk); },
					[show_sun_disk](scene::Scene& target) { target.setShowSunDisk(show_sun_disk); });
				scene_modified_ = true;
			}
			ImGui::SetItemTooltip("Show the sun in the sky at the light direction.");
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
		}
		if (!drawDetailsSection("Shadows", false)) break;
		int shadow_filter = static_cast<int>(light.shadow_filter);
		if (ImGui::Combo("Shadow filter", &shadow_filter, "PCF\0PCSS\0Unfiltered\0"))
		{
			light.shadow_filter = static_cast<scene::EShadowFilter>(shadow_filter);
			scene_modified_ = true;
		}
		ImGui::SetItemTooltip("Unfiltered uses one point-sampled depth comparison.");
		if (light.shadow_filter == scene::EShadowFilter::kPcss)
		{
			scene_modified_ |= ImGui::DragFloat("Angular radius", &light.shadow_light_angular_radius_degrees,
				0.05f, 0.0f, scene::kMaxShadowLightAngularRadiusDegrees, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Radius in degrees. Larger angles widen the penumbra. Zero uses PCF.");
		}
		break;
	}
	case ESceneSelection::kPointLight:
	{
		const auto lights = scene.getStandalonePointLights();
		if (selected_light_index_ < lights.size()) drawLightProperties(scene, lights[selected_light_index_], false);
		else scene_selection_ = ESceneSelection::kNone;
		break;
	}
	case ESceneSelection::kAreaLight:
	{
		const auto lights = scene.getStandaloneAreaLights();
		if (selected_light_index_ < lights.size()) drawLightProperties(scene, lights[selected_light_index_], false);
		else scene_selection_ = ESceneSelection::kNone;
		break;
	}
	case ESceneSelection::kEnvironment:
		drawSkyDetails(scene);
		break;
	case ESceneSelection::kFog:
		drawFogDetails(scene);
		break;
	case ESceneSelection::kCamera:
		drawCameraDetails(scene.getCamera());
		break;
	case ESceneSelection::kTerrain:
		drawTerrainDetails(scene);
		break;
	case ESceneSelection::kNone:
		break;
	}
	ImGui::PopID();
}


void EditorWorkspace::drawSkyDetails(scene::Scene& scene)
{
	ImGui::TextUnformatted("Sky Environment");
	if (drawDetailsSection("Environment Map"))
	{
		const auto path = asset::assetPath(scene.getEnvironmentPath());
		const auto relative = path.lexically_normal().lexically_relative(data_root_.lexically_normal());
		if (active_level_path_.extension() == ".bscene")
		{
			const auto* record = asset_index_ ? asset_index_->registry.find(relative) : nullptr;
			const float width = std::max(1.f, std::min(ImGui::GetContentRegionAvail().x, 256.f * dpi_scale_));
			const auto pos = ImGui::GetCursorScreenPos();
			ImGui::Dummy({ width, width * .5f });
			if (ImGui::IsItemVisible())
			{
				const asset::AssetId id{ record ? record->metadata.guid : asset::Guid{} };
				if (record) requestPreview(id, record->relative_path, asset::EAssetType::kTexture);
				const auto image = thumbnails_.find(id);
				if (record && image != thumbnails_.end() && !image->second.empty())
				{
					// HDR thumbnails store the 2:1 panorama in the middle of a square.
					preview::paint(image->second, { pos.x, pos.y - width * .25f }, width);
				}
				else
				{
					const bool pending = asset_scan_.valid() || asset_refresh_pending_ || (record && image == thumbnails_.end());
					const char* message = pending ? "Loading HDR..." : "Preview unavailable";
					auto* list = ImGui::GetWindowDrawList();
					list->AddRectFilled(pos, ImGui::GetItemRectMax(), ImGui::GetColorU32(ImGuiCol_FrameBg), 4.f);
					list->AddText({ pos.x + 6.f, pos.y + width * .25f - ImGui::GetFontSize() * .5f },
						ImGui::GetColorU32(ImGuiCol_TextDisabled), message);
				}
			}
		}
		ImGui::TextWrapped("%s", asset::assetPathText(path.filename()).c_str());
		ImGui::SetItemTooltip("%s", scene.getEnvironmentPath().c_str());
		if (ImGui::Button("Choose HDR...") && chooseSkyEnvironment(scene)) asset_refresh_pending_ = true;
		if (!environment_error_.empty()) ImGui::TextWrapped("%s", environment_error_.c_str());
	}
	if (drawDetailsSection("Lighting"))
	{
		const float before = scene.getDiffuseIblIntensity();
		float intensity = before;
		if (ImGui::DragFloat("Diffuse IBL", &intensity, .01f, 0.f, scene::kMaxDiffuseIblIntensity, "%.2f", ImGuiSliderFlags_AlwaysClamp))
		{
			scene.setDiffuseIblIntensity(intensity);
			const auto item = ImGui::GetItemID();
			recordEdit("Change Diffuse IBL",
				[before](scene::Scene& target) { target.setDiffuseIblIntensity(before); },
				[intensity](scene::Scene& target) { target.setDiffuseIblIntensity(intensity); },
				gesture_open_ && inspector_edit_item_ == item && !ImGui::IsItemActivated());
			inspector_edit_item_ = item;
			gesture_open_ = ImGui::IsItemActive();
			gesture_gizmo_ = false;
		}
		ImGui::SetItemTooltip("Intensity of diffuse lighting from the environment map.");
	}
}


void EditorWorkspace::drawFogDetails(scene::Scene& scene)
{
	ImGui::TextUnformatted("Exponential Height Fog");
	ImGui::TextDisabled("Rendering pending");
	auto& fog = scene.getFog();
	if (drawDetailsSection("Fog"))
	{
		scene_modified_ |= ImGui::Checkbox("Enabled", &fog.enabled);
		scene_modified_ |= ImGui::DragFloat("Density", &fog.density, .005f, 0.f, 10.f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
		float color[] = { fog.color.x, fog.color.y, fog.color.z };
		if (ImGui::ColorEdit3("Color", color) && isFinite(color))
		{
			fog.color = { color[0], color[1], color[2] };
			scene_modified_ = true;
		}
	}
	if (drawDetailsSection("Height"))
	{
		scene_modified_ |= ImGui::DragFloat("Base height", &fog.base_height, .1f, 0.f, 0.f, "%.2f m");
		scene_modified_ |= ImGui::DragFloat("Falloff", &fog.height_falloff, .005f, 0.f, 10.f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	}
}


void EditorWorkspace::drawTerrainDetails(scene::Scene& scene)
{
	const auto* terrain = scene.getTerrain();
	if (!terrain) return;
	ImGui::TextUnformatted("Terrain");
	if (drawDetailsSection("Dimensions") &&
		ImGui::BeginTable("Terrain dimensions", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings))
	{
		const auto row = [](const char* name, const std::string& value)
		{
			ImGui::TableNextColumn();
			ImGui::TextDisabled("%s", name);
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(value.c_str());
		};
		const auto size = terrain->getSizeMeters();
		const auto chunks = terrain->getChunksPerAxis();
		const auto samples = terrain->getSamplesPerAxis();
		row("World size", std::format("{:.0f} x {:.0f} m", size, size));
		row("Chunks", std::format("{} x {}", chunks, chunks));
		row("Cell size", std::format("{:.2f} m", scene::Terrain::kCellSize));
		row("Height samples", std::format("{} x {}", samples, samples));
		ImGui::EndTable();
	}
	if (drawDetailsSection("Material")) drawTerrainMaterial(scene);
	if (drawDetailsSection("Tools") && ImGui::Button("Open Terrain Editor"))
	{
		terrain_editor_active_ = true;
		place_objects_active_ = false;
		foliage_editor_active_ = false;
		gesture_open_ = false;
	}
}


void EditorWorkspace::drawCameraDetails(scene::Camera& camera)
{
	const scene::Camera before = camera;
	const bool fps = camera.getType() == scene::ECameraType::kFps;
	const float before_speed = fps ? static_cast<const scene::FpsCamera&>(camera).getMoveSpeed() : 0.0f;
	float speed = before_speed;
	uint32_t edited_item = 0;
	bool changed = false;
	bool merge = false;
	const auto track_edit = [&](AxisEdit axis = {})
	{
		changed = true;
		edited_item = axis.id ? axis.id : ImGui::GetItemID();
		merge = gesture_open_ && edited_item != 0 && inspector_edit_item_ == edited_item &&
			!(axis.id ? axis.activated : ImGui::IsItemActivated());
	};

	ImGui::TextUnformatted(fps ? "Camera  /  FPS" : "Camera");
	math::Vector3 position = camera.getPosition();
	math::Vector3 target = camera.getTarget();
	math::Vector3 up = camera.getUp();
	bool pose_changed = false;
	if (drawDetailsSection("Transform") && beginTransformTable())
	{
		AxisEdit axis;
		if (drawAxisRow("Position", position, .05f, "World position", &axis))
		{
			target += position - camera.getPosition();
			pose_changed = true;
		}
		pose_changed |= drawAxisRow("Look At", target, .05f, "Target in world coordinates", &axis);
		if (!fps) pose_changed |= drawAxisRow("Up", up, .01f, "Camera up vector", &axis);
		if (pose_changed) track_edit(axis);
		ImGui::EndTable();
	}
	if (pose_changed)
	{
		const math::Vector3 forward = target - position;
		const float forward_squared = forward.dot(forward);
		const float up_squared = up.dot(up);
		constexpr float kMinDirectionSquared = 0.000001f;
		const bool has_directions = std::isfinite(forward_squared) && std::isfinite(up_squared) &&
			forward_squared > kMinDirectionSquared && up_squared > kMinDirectionSquared;
		if (has_directions && std::abs(math::normalize(forward).dot(math::normalize(up))) < 0.9999f)
		{
			camera.setLookAt(position, target, up);
		}
		else
		{
			changed = false;
		}
	}

	if (drawDetailsSection("Projection"))
	{
		float fov_degrees = math::degrees(camera.getFovY());
		if (ImGui::DragFloat("Vertical FOV", &fov_degrees, 0.25f, 1.0f, 179.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp) &&
			std::isfinite(fov_degrees))
		{
			camera.setFovY(math::radians(fov_degrees));
			track_edit();
		}
		float near_plane = camera.getNearPlane();
		float far_plane = camera.getFarPlane();
		const auto is_valid_clip_range = [](float near_plane, float far_plane)
		{
			return near_plane > 0.0f && far_plane > near_plane && std::isfinite((far_plane / (far_plane - near_plane)) * near_plane);
		};
		if (ImGui::DragFloat("Near Clip", &near_plane, 0.01f, 0.0f, 0.0f, "%.3f m") &&
			near_plane >= 0.001f && is_valid_clip_range(near_plane, far_plane))
		{
			camera.setNearFar(near_plane, far_plane);
			track_edit();
		}
		if (ImGui::DragFloat("Far Clip", &far_plane, 1.0f, 0.0f, 0.0f, "%.2f m") &&
			is_valid_clip_range(camera.getNearPlane(), far_plane))
		{
			camera.setNearFar(camera.getNearPlane(), far_plane);
			track_edit();
		}
	}
	if (fps && drawDetailsSection("Movement", false) &&
		ImGui::DragFloat("Move Speed", &speed, 0.1f, 0.0f, kMaxCameraSpeed, "%.2f m/s", ImGuiSliderFlags_AlwaysClamp) &&
		std::isfinite(speed))
	{
		static_cast<scene::FpsCamera&>(camera).setMoveSpeed(speed);
		track_edit();
	}

	if (changed)
	{
		const auto apply_camera = [](scene::Scene& scene, const scene::Camera& value, float move_speed)
		{
			scene::Camera& camera = scene.getCamera();
			camera = value;
			if (camera.getType() == scene::ECameraType::kFps)
			{
				static_cast<scene::FpsCamera&>(camera).setMoveSpeed(move_speed);
			}
		};
		const scene::Camera after = camera;
		const float after_speed = fps ? static_cast<const scene::FpsCamera&>(camera).getMoveSpeed() : 0.0f;
		recordEdit("Edit Camera", [apply_camera, before, before_speed](scene::Scene& scene) { apply_camera(scene, before, before_speed); },
			[apply_camera, after, after_speed](scene::Scene& scene) { apply_camera(scene, after, after_speed); }, merge);
		inspector_edit_item_ = edited_item;
		gesture_open_ = ImGui::IsAnyItemActive();
		gesture_gizmo_ = false;
	}
}

} // namespace editor
