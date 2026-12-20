#pragma once

#ifndef BOREAL_DEPLOY
#include "debug/passmapdiagnostics.hpp"
#endif

#include "deferredpasses.hpp"
#include "frameresources.hpp"
#include "renderer.h"
#include "staticmeshdraw.hpp"

#include <engine/math/matrix.h>
#include <engine/render/interface/texture.h>
#include <engine/render/interface/buffer.h>

#include <vector>

namespace scene {
class Scene;
class Camera;
}  // namespace scene

namespace render {
class IPipelineState;
struct SoftwareGiReceivers;
class RadeonRaysScene;
class ITexture;
class RenderMeshCache;
class EnvironmentLightingCache;
}  // namespace render


namespace render {

class DeferredRenderer final : public IRenderer
{
public:
	static std::unique_ptr<DeferredRenderer> create(IRenderDevice& render_device, const RenderSettings& render_settings);

	void render(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target, ERenderOutput output,
		float delta_seconds = 1.0f / 60.0f) override;
	FenceValue prepareSceneResources(const scene::Scene& scene) override;
	bool hasModelResources(const std::string& path) const override;
	void setAmbientOcclusion(EAmbientOcclusion implementation) override;
	void setTaaImplementation(ETaaImplementation implementation) override;
	void invalidateMotionHistory() override;
	void invalidateExposureHistory() override;
	void resize(uint32_t width, uint32_t height) override;
#ifndef BOREAL_DEPLOY
	std::span<const DirectionalShadowVolume> getDirectionalShadowVolumes() const override;
	std::optional<GpuMeshCullingStats> getGpuMeshCullingStats() const override;
	std::optional<PointLightCullingStats> getPointLightCullingStats() const override;
	std::optional<RayTraceStats> getRayTraceStats() const override;
	std::optional<BvhStats> getBvhStats() const override;
	const RenderPassFrameStatus& getPassFrameStatus() const override { return pass_map_.statuses; }
	const PassMapResourceInfos& getPassMapResourceInfos() const override { return pass_map_.resources; }
	const PassMapFrameGraph& getPassMapFrameGraph() const override { return pass_map_.graph; }
	ViewportPick renderViewport(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
		const ViewportRenderSettings& settings, float delta_seconds = 1.0f / 60.0f) override;
#endif

	~DeferredRenderer() override;

private:
	DeferredRenderer(IRenderDevice& render_device, const RenderSettings& render_settings);

	struct FrameContext;
	void beginFrame(const FrameContext& frame);
	void prepareScene(FrameContext& frame);
	void updateMeshDraws(FrameContext& frame, FenceValue upload_fence);
	void renderGeometry(FrameContext& frame);
	void prepareLighting(FrameContext& frame);
	void renderShadows(FrameContext& frame);
	bool traceReflections(const FrameContext& frame);
	SoftwareGiReceivers prepareLightingInputs(FrameContext& frame);
	void renderDeferredLighting(const FrameContext& frame);
	void renderIndirectLighting(FrameContext& frame, const SoftwareGiReceivers& gi_receivers);
	void renderSky(FrameContext& frame);
	ITexture& renderReflections(FrameContext& frame, const SoftwareGiReceivers& gi_receivers);
	void renderTranslucency(const FrameContext& frame, ITexture& scene_color_hdr);
	void renderPostprocess(const FrameContext& frame, ITexture& scene_color_hdr, ITexture& output_target,
		ERenderOutput output, float delta_seconds);
	void endFrame(const FrameContext& frame);

	bool resizeFrameTargets(uint32_t width, uint32_t height);
	RadeonRaysScene* getRadeonRaysScene();

#ifndef BOREAL_DEPLOY
	void pickMesh(const scene::Scene& scene, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection, const MeshLodView& lod_view);
	void drawWorldGrid(const scene::Camera& camera, ITexture& scene_color, float spacing);
#endif

private:
	FrameResources resources_;
	DeferredPasses passes_;
	bool software_gi_initialized_ = false;
	bool radeon_rays_scene_initialized_ = false;
#ifndef BOREAL_DEPLOY
	uint64_t ray_trace_frame_ = 0;
#endif

	math::Matrix4x4 previous_view_projection_{};
	StaticMeshDrawLists scene_mesh_draws_;
	ActorWorldTransforms scene_mesh_transforms_;
	std::weak_ptr<const scene::StaticMeshChanges> scene_mesh_changes_;
	uint64_t cached_scene_mesh_revision_ = 0;
	uint64_t mesh_snapshot_version_ = 0;
	uint64_t mesh_instance_version_ = 0;
	uint64_t ray_geometry_version_ = 0;
	uint64_t translucent_version_ = 0;
	uint32_t mesh_frame_index_ = 0;
	std::vector<StaticMeshTransformUpdate> mesh_transform_updates_;
	size_t opaque_mesh_count_ = 0;
	bool mesh_resources_changed_ = false;
	bool mesh_history_valid_ = false;
	std::vector<uint32_t> point_shadow_order_;
	FenceValue terrain_last_use_ = 0;
	FenceValue foliage_last_use_ = 0;
	bool rendered_terrain_last_frame_ = false;
	bool rendered_foliage_last_frame_ = false;
	bool used_taa_jitter_ = false;
#ifndef BOREAL_DEPLOY
	IPipelineState* world_grid_pipeline_ = nullptr;
	bool world_grid_pipeline_unavailable_ = false;
	PassMapDiagnostics pass_map_;
	ViewportPick pick_result_;
	uint32_t pick_x_ = UINT32_MAX;
	uint32_t pick_y_ = UINT32_MAX;
	std::weak_ptr<scene::StaticMeshActor> isolated_actor_;
	uint32_t isolated_node_ = UINT32_MAX;
	std::shared_ptr<scene::StaticMeshActor> placement_preview_;
	std::weak_ptr<scene::StaticMeshActor> cached_placement_preview_;
	std::weak_ptr<scene::StaticMeshActor> cached_isolated_actor_;
	uint64_t cached_preview_revision_ = 0;
	uint32_t cached_isolated_node_ = UINT32_MAX;
	bool previous_viewport_had_placement_preview_ = false;
	EDebugRenderView previous_viewport_debug_view_ = EDebugRenderView::kFinal;
	float viewport_grid_spacing_ = 0.0f;
	float previous_viewport_grid_spacing_ = 0.0f;
#endif

	std::unique_ptr<EnvironmentLightingCache> environment_lighting_cache_;
	std::unique_ptr<RenderMeshCache> render_mesh_cache_;
};

}  // namespace render
