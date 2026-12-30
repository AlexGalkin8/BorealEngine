#pragma once

#include "assetfiles.hpp"
#include "foliagebrush.h"
#include "levelpackager.h"
#include "levelstorage.h"

#include <engine/viewporthost.h>
#include <engine/asset/assetid.h>
#include <engine/core/asset/modelnode.h>
#include <engine/math/quaternion.h>
#include <engine/math/aabb.h>
#include <engine/render/renderer.h>

#include <array>
#include <future>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>


struct ImDrawList;


namespace math {
struct Transform;
}


namespace scene {
class StaticMeshActor;
class Terrain;
struct DirectionalLight;
struct ModelNodeTransformOverride;
struct PointLight;
struct TerrainMaterial;
}


namespace editor
{

class EditorWorkspace final : public engine::IViewportHost
{
public:
	EditorWorkspace(const std::filesystem::path& settings_path, const std::filesystem::path& project);
	~EditorWorkspace() override;
	void closeAfterRenderFailure(const scene::Scene& scene, std::string_view level_name);
	bool confirmClose(const scene::Scene& scene, std::string_view level_name) override;
	void configureWindow(const platform::IWindow& window) override;
	void configureGui(float dpi_scale) override;
	Frame beginViewport(bool playing, bool fullscreen, bool can_keep_play_terrain, const Levels& levels, const scene::Scene& scene) override;
	void applyPlayTerrain(scene::Scene& scene, std::shared_ptr<const scene::Terrain> terrain) override;
	bool drawViewport(const render::ITexture* texture, scene::Scene& scene, scene::Camera& camera, bool playing) override;
	void getGameViewportOrigin(float& x, float& y) const override { x = viewport_min_.x; y = viewport_min_.y; }
	Size getGameViewportSize() const override { return viewport_size_; }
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
		kGroup,
		kDirectionalLight,
		kPointLight,
		kAreaLight,
		kEnvironment,
		kFog,
		kCamera,
		kTerrain,
	};

	enum class ETerrainTool
	{
		kNone,
		kDigTrench,
		kRaise,
		kLower,
		kSmooth,
		kFlatten,
		kCrater,
		kPaintCover,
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

	struct TerrainStroke
	{
		std::shared_ptr<const scene::Terrain> terrain;
		ETerrainTool tool;
		std::vector<math::Vector2> points;
		float radius;
		float strength;
		float target_height;
		uint8_t target_exposure;
	};

	struct FoliageStroke
	{
		std::shared_ptr<const scene::Terrain> terrain;
		std::shared_ptr<const scene::FoliageLayer> layer;
		FoliageBrushSettings settings;
		std::vector<FoliageBrushSegment> segments;
		bool connected = false;
	};

	void recordEdit(const char* label, EditAction undo, EditAction redo, bool merge = false);
	void recordActorTransform(const math::Transform& before, const math::Transform& after, bool gizmo);
	void recordNodeTransform(const scene::ModelNodeTransformOverride& before, const scene::ModelNodeTransformOverride& after, bool gizmo);
	bool canMergeTransform(bool gizmo);
	bool hasUnsavedChanges() const;
	uint64_t getEditRevision() const;
	void applyEditHistory(scene::Scene& scene);
	void setActorFolder(const std::shared_ptr<scene::StaticMeshActor>& actor, size_t folder_id);

	void drawMenuBar(bool playing, bool can_keep_play_terrain, const Levels& levels, const scene::Scene& scene, Frame& frame);
	void drawLevelDialogs(const Levels& levels, const scene::Scene& scene, Frame& frame);
	void drawLevelLoadingWindow(const Levels& levels, std::string_view requested_scene) const;
	void drawPackageDialogs(const Levels& levels, const scene::Scene& scene);
	void startPackaging(const std::string& startup_level, std::span<const std::string> levels = {});
	bool saveActiveLevel(const scene::Scene& scene);
	void requestOpenLevel(const std::string& name, Frame& frame);
	EPlayRequest drawViewportToolbar(bool playing);
	void drawGridToolbar();
	void drawObjectToolbar(bool playing);
	void drawAddSceneObjectMenu(const scene::Scene& scene);
	void placeSceneObject(scene::Scene& scene, const scene::Camera& viewport_camera);
	bool hasSceneObject(const scene::Scene& scene, ESceneSelection kind) const;
	bool chooseSkyEnvironment(scene::Scene& scene);
	void drawObjectSidebar(scene::Scene& scene, bool playing);
	void drawAssetBrowser(scene::Scene& scene);
	void drawAssetControls(bool open_menu);
	void navigateAssets(const std::filesystem::path& folder);
	void drawPlacementSidebar(scene::Scene& scene);
	bool loadPlacementModel(scene::Scene& scene, const std::filesystem::path& path);
	void updateObjectPlacement(scene::Scene& scene, const scene::Camera& camera, bool viewport_hovered);
	void placeModel(scene::Scene& scene, const math::Vector3& position);
	void drawFoliageSidebar(scene::Scene& scene);
	bool loadFoliageModel(scene::Scene& scene, const std::filesystem::path& path);
	void updateFoliageTool(scene::Scene& scene, const scene::Camera& camera, bool viewport_hovered);
	void applyFoliageEdit(const char* label, scene::Scene& scene, std::shared_ptr<const scene::FoliageLayer> layer);
	void drawTerrainSidebar(scene::Scene& scene);
	void drawHeightmapImport(scene::Scene& scene);
	void applyTerrainEdit(const char* label, scene::Scene& scene, std::shared_ptr<const scene::Terrain> terrain);
	void drawTerrainMaterial(scene::Scene& scene);
	void applyTerrainMaterial(scene::Scene& scene, const scene::TerrainMaterial& material);
	void updateTerrainTool(scene::Scene& scene, const scene::Camera& camera, bool viewport_hovered);
	bool drawGizmo(scene::Scene& scene, scene::StaticMeshActor* actor, const scene::Camera& camera);
	bool drawModelNodeGizmo(scene::StaticMeshActor& actor, const scene::Camera& camera);
	bool drawLightGuides(scene::Scene& scene, const scene::Camera& camera, bool interactive);
	bool drawPositionGizmo(scene::Scene& scene, const scene::Camera& camera);
	bool drawDirectionalLightGuide(scene::DirectionalLight& light, const scene::Camera& camera);
	bool drawCameraGuide(const scene::Camera& scene_camera, const scene::Camera& viewport_camera, bool interactive);
	void drawOutlinerHeader();
	bool drawOutlinerRow(const char* id, const char* name, const char* type, int flags, std::string_view parent = {}) const;
	std::shared_ptr<scene::StaticMeshActor> drawOutliner(scene::Scene& scene);
	void focusSelection(const scene::Scene& scene, scene::Camera& camera) const;
	void drawLightingFolder(scene::Scene& scene);
	void drawSceneItem(const char* label, ESceneSelection kind, size_t index = 0, const char* type = "Light");
	void selectSceneItem(ESceneSelection kind, size_t index = 0);
	void drawModelFolder(const std::vector<std::shared_ptr<scene::StaticMeshActor>>& actors, size_t folder_id, bool show_all);
	void drawOutlinerActor(const std::shared_ptr<scene::StaticMeshActor>& actor, std::span<const uint8_t> visible_nodes,
		std::string_view parent_name = {});
	void acceptActorDrop(size_t folder_id);
	void requestFolderDialog(size_t folder_id, bool rename);
	void drawFolderDialog();
	void drawModelNode(const std::shared_ptr<scene::StaticMeshActor>& actor, uint32_t node_index, std::span<const uint8_t> visible_nodes);
	void selectActor(const std::shared_ptr<scene::StaticMeshActor>& actor);
	void drawGroups(scene::Scene& scene);
	bool isGroupSelected(asset::Guid id) const;
	void selectGroup(asset::Guid id, bool toggle);
	void transformSelection(scene::Scene& scene, const math::Transform& before, const math::Transform& after, bool gizmo);
	void drawMeshBindings(scene::Scene& scene, const std::shared_ptr<scene::StaticMeshActor>& actor);
	void updateModelSelection(const scene::Scene& scene);
	void drawModelActions(scene::Scene& scene);
	bool drawDetailsSection(const char* label, bool expanded = true);
	void drawMobility(scene::StaticMeshActor& actor);
	bool drawModelProperties(const ModelPlacement& branch, scene::Scene& scene);
	void drawModelRendering(scene::Scene& scene, const ModelPlacement& branch);
	bool drawTransformSpace(asset::Guid parent);
	bool drawComponentTree(scene::Scene& scene, const ModelPlacement& branch, const char* name, asset::Guid& selected);
	void drawComponentTransform(scene::Scene& scene, const std::shared_ptr<scene::StaticMeshActor>& actor);
	void requestPreview(asset::AssetId id, const std::filesystem::path& relative, asset::EAssetType type);
	bool saveActiveModel();
	bool confirmCloseModel();
	void drawModelTools();
	void chooseModelImport();
	math::AABB modelBounds(const scene::Scene& scene) const;
	void drawParent(scene::Scene& scene, asset::Guid child, asset::Guid parent);
	void drawDetails(scene::Scene& scene, scene::StaticMeshActor& actor);
	template<class Light>
	void drawLightProperties(scene::Scene& scene, Light light, bool attached);
	void drawSceneDetails(scene::Scene& scene);
	void drawSkyDetails(scene::Scene& scene);
	void drawFogDetails(scene::Scene& scene);
	void drawTerrainDetails(scene::Scene& scene);
	void drawCameraDetails(scene::Camera& camera);

private:
	std::filesystem::path settings_path_;
	LevelPackager level_packager_;
	std::string package_level_name_;
	std::string package_startup_level_;
	std::vector<std::string> package_levels_;
	bool packaging_project_ = false;
	bool package_status_visible_ = false;
	bool about_visible_ = false;
	std::filesystem::path active_level_path_;
	std::filesystem::path data_root_;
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
	ESceneSelection scene_object_requested_ = ESceneSelection::kNone;
	asset::Guid selected_group_;
	std::vector<asset::Guid> additional_models_;
	bool pick_ctrl_ = false;
	bool pick_context_ = false;
	bool viewport_right_pressed_ = false;
	std::map<asset::Guid, asset::Guid> model_parents_;
	std::vector<size_t> outlined_actors_;
	bool model_menu_ = false;
	std::filesystem::path open_model_;
	std::filesystem::path import_source_;
	struct ModelDocument;
	std::shared_ptr<ModelDocument> model_document_;
	bool import_materials_ = true;
	bool import_lights_ = true;
	float import_scale_ = 1.f;
	int import_pivot_ = 0;
	std::string import_error_;
	std::array<char, 96> group_name_{};
	std::array<char, 128> model_name_{};
	std::string model_save_error_;
	bool local_space_ = false;
	size_t selected_light_index_ = 0;
	asset::Guid selected_component_{};
	asset::Guid details_root_{};
	asset::Guid details_component_{};
	uint32_t selected_node_index_ = asset::ModelNode::kNoParent;
	std::string model_error_;
	std::string environment_error_;
	std::string active_scene_name_;
	std::string pending_scene_name_;
	std::string level_to_delete_;
	std::string level_error_;
	std::array<char, 96> new_level_name_ = {};
	math::Vector3 rotation_degrees_ = {};
	math::Quaternion displayed_rotation_;
	std::weak_ptr<scene::StaticMeshActor> remove_actor_;
	EGizmoOperation gizmo_operation_ = EGizmoOperation::kMove;
	float dpi_scale_ = 1.0f;
	float sidebar_width_ = 340.0f;
	float sidebar_drag_start_width_ = 0.0f;
	float outliner_name_ratio_ = 0.74f;
	float outliner_height_ratio_ = 0.0f;
	float outliner_drag_start_ = 0.0f;
	float outliner_type_x_ = 0.0f;
	Size viewport_size_;
	bool fullscreen_viewport_ = false;
	bool terrain_editor_active_ = false;
	bool asset_browser_visible_ = false;
	bool asset_refresh_pending_ = true;
	std::string asset_scan_error_;
	std::shared_ptr<const AssetFileIndex> asset_index_;
	std::future<AssetFileIndex> asset_scan_;
	std::filesystem::path asset_folder_;
	std::filesystem::path selected_folder_;
	bool asset_details_visible_ = false;
	bool asset_scroll_reset_ = false;
	std::filesystem::path operation_source_;
	std::filesystem::path operation_folder_;
	EAssetOperation asset_operation_ = EAssetOperation::kNewFolder;
	std::array<char, 1024> asset_name_{};
	std::string asset_operation_message_;
	asset::Guid asset_selection_;
	asset::AssetId product_selection_;
	std::map<asset::AssetId, std::vector<uint32_t>> thumbnails_;
	std::future<std::vector<uint32_t>> preview_job_;
	asset::AssetId preview_id_;
	uint64_t preview_generation_ = 0;
	bool preview_paused_ = false;
	uint64_t asset_generation_ = 0;
	std::array<char, 192> asset_filter_{};

	bool place_objects_active_ = false;
	bool placement_preview_visible_ = false;
	bool placement_waiting_for_cursor_move_ = false;
	asset::Guid placement_asset_;
	std::shared_ptr<scene::StaticMeshActor> placement_model_;
	std::string placement_error_;
	bool foliage_editor_active_ = false;
	FoliageBrushSettings foliage_brush_;
	std::optional<FoliageStroke> foliage_stroke_;
	std::string foliage_error_;
	int terrain_create_size_ = 0;
	ETerrainTool terrain_tool_ = ETerrainTool::kNone;
	float trench_width_ = 3.0f;
	float trench_depth_ = 1.0f;
	float sculpt_radius_ = 6.0f;
	float crater_radius_ = 5.0f;
	float crater_depth_ = 1.25f;
	float paint_radius_ = 2.0f;
	int paint_strength_ = 100;
	int paint_target_ = 0;
	float sculpt_strength_ = 2.0f;
	int smooth_strength_ = 50;
	int flatten_strength_ = 100;
	float flatten_target_height_ = 0.0f;
	bool picking_flatten_height_ = false;
	std::optional<TerrainStroke> terrain_stroke_;
	std::vector<uint16_t> heightmap_samples_;
	std::string heightmap_name_;
	std::string heightmap_error_;
	float heightmap_black_ = 0.0f;
	float heightmap_white_ = 10.0f;
	std::string terrain_material_error_;
	bool camera_active_ = false;
	float viewport_camera_speed_ = -1.0f;
	bool viewport_speed_edited_ = false;
	bool focus_requested_ = false;
	bool reveal_selection_ = false;
	uint32_t pick_x_ = UINT32_MAX;
	uint32_t pick_y_ = UINT32_MAX;
	render::EDebugRenderView debug_view_ = render::EDebugRenderView::kFinal;
	bool isolate_selected_mesh_ = false;
	bool show_light_guides_ = true;
	bool show_shadow_coverage_ = false;
	bool show_camera_guide_ = true;
	bool show_world_grid_ = true;
	bool snap_to_grid_ = false;
	int world_grid_step_index_ = 2;
	int grid_snap_step_index_ = 2;
	ImDrawList* viewport_draw_list_ = nullptr;
	math::Vector2 viewport_min_;
	math::Vector2 viewport_max_;
	std::vector<Edit> edits_;
	size_t edit_cursor_ = 0;
	uint64_t next_edit_revision_ = 1;
	uint64_t saved_edit_revision_ = 0;
	std::weak_ptr<scene::StaticMeshActor> gesture_actor_;
	uint32_t gesture_node_ = asset::ModelNode::kNoParent;
	size_t gesture_light_index_ = SIZE_MAX;
	uint32_t inspector_edit_item_ = 0;
	bool gesture_open_ = false;
	bool gesture_gizmo_ = false;
	bool undo_requested_ = false;
	bool redo_requested_ = false;
	bool scene_modified_ = false;
};

} // namespace editor
