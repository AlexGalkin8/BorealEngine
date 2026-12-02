#pragma once

#include "levelpackager.h"
#include "levelstorage.h"

#include <engine/viewporthost.h>
#include <engine/core/asset/modelnode.h>
#include <engine/math/quaternion.h>
#include <engine/render/renderer.h>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>


struct ImDrawList;


namespace math {
struct Transform;
}


namespace scene {
class StaticMeshActor;
struct DirectionalLight;
struct ModelNodeTransformOverride;
struct PointLight;
}


namespace editor
{

class EditorWorkspace final : public engine::IViewportHost
{
public:
	EditorWorkspace(const std::filesystem::path& settings_path, const std::filesystem::path& project);
	bool confirmClose(const scene::Scene& scene, std::string_view level_name) override;
	void configureWindow(const platform::IWindow& window) override;
	void configureGui(float dpi_scale) override;
	Frame beginViewport(bool playing, bool fullscreen, const Levels& levels, const scene::Scene& scene) override;
	bool drawViewport(const render::ITexture* texture, scene::Scene& scene, scene::Camera& camera, bool playing) override;
	void getGameViewportOrigin(float& x, float& y) const override { x = viewport_min_.x; y = viewport_min_.y; }
	render::ViewportRenderSettings getViewportRenderSettings() const override;
	void applyViewportPick(const render::ViewportPick& pick) override;
	void drawShadowCoverage(std::span<const render::DirectionalShadowVolume> volumes, const scene::Camera& camera) override;

private:
	enum class EGizmoOperation
	{
		kMove,
		kRotate,
		kScale,
	};

	enum class ESceneSelection
	{
		kNone,
		kLevel,
		kDirectionalLight,
		kPointLight,
		kEnvironment,
		kCamera,
	};

private:
	using EditAction = std::function<void(scene::Scene&)>;

	struct Edit
	{
		const char* label;
		EditAction undo;
		EditAction redo;
		uint64_t revision = 0;
	};

	void recordEdit(const char* label, EditAction undo, EditAction redo, bool merge = false);
	void recordActorTransform(const math::Transform& before, const math::Transform& after, bool gizmo);
	void recordNodeTransform(const scene::ModelNodeTransformOverride& before, const scene::ModelNodeTransformOverride& after, bool gizmo);
	bool canMergeTransform(bool gizmo);
	bool hasUnsavedChanges() const;
	uint64_t getEditRevision() const;
	void applyEditHistory(scene::Scene& scene);
	void setActorFolder(const std::shared_ptr<scene::StaticMeshActor>& actor, size_t folder_id);

	void drawMenuBar(bool playing, const Levels& levels, const scene::Scene& scene, Frame& frame);
	void drawLevelDialogs(const Levels& levels, const scene::Scene& scene, Frame& frame);
	void drawLevelLoadingWindow(const Levels& levels, std::string_view requested_scene) const;
	void drawPackageDialogs(const Levels& levels, const scene::Scene& scene);
	void startPackaging(const std::string& startup_level, std::span<const std::string> levels = {});
	bool saveActiveLevel(const scene::Scene& scene);
	void requestOpenLevel(const std::string& name, Frame& frame);
	EPlayRequest drawViewportToolbar(bool playing);
	bool drawGizmo(scene::StaticMeshActor& actor, const scene::Camera& camera);
	bool drawModelNodeGizmo(scene::StaticMeshActor& actor, const scene::Camera& camera);
	void drawPointLightGuides(const scene::Scene& scene, const scene::Camera& camera) const;
	bool drawPointLightGizmo(scene::PointLight& light, const scene::Camera& camera);
	bool drawDirectionalLightGuide(scene::DirectionalLight& light, const scene::Camera& camera);
	std::shared_ptr<scene::StaticMeshActor> drawOutliner(scene::Scene& scene);
	void focusSelection(const scene::Scene& scene, scene::Camera& camera) const;
	void drawLightingFolder(scene::Scene& scene);
	void drawSceneItem(const char* label, ESceneSelection kind, size_t index = 0);
	void drawModelFolder(const std::vector<std::shared_ptr<scene::StaticMeshActor>>& actors, size_t folder_id, bool show_all);
	void drawOutlinerActor(const std::shared_ptr<scene::StaticMeshActor>& actor, std::span<const uint8_t> visible_nodes);
	void acceptActorDrop(size_t folder_id);
	void requestFolderDialog(size_t folder_id, bool rename);
	void drawFolderDialog();
	void drawModelNode(const std::shared_ptr<scene::StaticMeshActor>& actor, uint32_t node_index, std::span<const uint8_t> visible_nodes);
	void selectActor(const std::shared_ptr<scene::StaticMeshActor>& actor);
	void drawDetails(scene::StaticMeshActor& actor);
	void drawSceneDetails(scene::Scene& scene);

private:
	std::filesystem::path settings_path_;
	LevelPackager level_packager_;
	std::string package_level_name_;
	std::string package_startup_level_;
	std::vector<std::string> package_levels_;
	bool packaging_project_ = false;
	bool package_status_visible_ = false;
	std::filesystem::path active_level_path_;
	std::weak_ptr<scene::StaticMeshActor> selection_;
	OutlinerLayout outliner_;
	std::array<char, 128> folder_name_ = {};
	std::array<char, 128> outliner_search_ = {};
	const scene::StaticMeshActor* moved_actor_ = nullptr;
	size_t drop_folder_id_ = 0;
	size_t dialog_folder_id_ = 0;
	bool folder_dialog_requested_ = false;
	bool rename_folder_ = false;
	ESceneSelection scene_selection_ = ESceneSelection::kNone;
	size_t selected_light_index_ = 0;
	uint32_t selected_node_index_ = asset::ModelNode::kNoParent;
	std::string model_error_;
	std::string active_scene_name_;
	std::string pending_scene_name_;
	std::string level_to_delete_;
	std::string level_error_;
	std::array<char, 96> new_level_name_ = {};
	math::Vector3 rotation_degrees_ = {};
	math::Quaternion displayed_rotation_;
	bool add_model_requested_ = false;
	bool add_model_with_camera_and_light_requested_ = false;
	bool remove_requested_ = false;
	EGizmoOperation gizmo_operation_ = EGizmoOperation::kMove;
	float dpi_scale_ = 1.0f;
	float sidebar_width_ = 340.0f;
	Size viewport_size_;
	bool fullscreen_viewport_ = false;
	bool camera_active_ = false;
	bool focus_requested_ = false;
	bool reveal_selection_ = false;
	uint32_t pick_x_ = UINT32_MAX;
	uint32_t pick_y_ = UINT32_MAX;
	render::EDebugRenderView debug_view_ = render::EDebugRenderView::kFinal;
	bool isolate_selected_mesh_ = false;
	bool show_light_guides_ = true;
	bool show_shadow_coverage_ = false;
	ImDrawList* viewport_draw_list_ = nullptr;
	math::Vector2 viewport_min_;
	math::Vector2 viewport_max_;
	std::vector<Edit> edits_;
	size_t edit_cursor_ = 0;
	uint64_t next_edit_revision_ = 1;
	uint64_t saved_edit_revision_ = 0;
	std::weak_ptr<scene::StaticMeshActor> gesture_actor_;
	uint32_t gesture_node_ = asset::ModelNode::kNoParent;
	bool gesture_open_ = false;
	bool gesture_gizmo_ = false;
	bool undo_requested_ = false;
	bool redo_requested_ = false;
	bool scene_modified_ = false;
};

} // namespace editor
