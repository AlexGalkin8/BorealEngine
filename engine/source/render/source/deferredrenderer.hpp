#pragma once

#ifndef BOREAL_DEPLOY
#include "debug/passmapdiagnostics.hpp"
#endif

#include "passes/forwardtranslucencypass.hpp"
#include "passes/shadows/shadowdrawbatch.hpp"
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
class ISkyPass;
class IAmbientOcclusionPass;
class DirectionalShadowPass;
class PointShadowPass;
class GpuMeshCullingPass;
class PostprocessPass;
class DeferredLightingPass;
class IGlobalIlluminationPass;
class SoftwareGiPass;
struct SoftwareGiReceivers;
class RadeonRaysScene;
class ScreenSpaceReflectionsPass;
class ScreenSpaceDepthPyramid;
class ITexture;
class FrameTargetResize;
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

	bool initTextures();
	void allocateResizableTextures(uint32_t width, uint32_t height, FrameTargetResize& targets);
	bool initPipelineStates();
	RadeonRaysScene* getRadeonRaysScene();

	void depthPrepass(std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection, const GpuMeshCullingOutput* gpu_meshes,
		const MeshLodView& lod_view);
	void gBufferPass(std::span<const StaticMeshDraw> meshes, std::span<const StaticMeshDraw> terrain,
		const TerrainMeshes& layers, const math::Matrix4x4& view_projection, const GpuMeshCullingOutput* gpu_meshes,
		const MeshMotionFrame& motion_frame, const MeshLodView& lod_view);
#ifndef BOREAL_DEPLOY
	void pickMesh(const scene::Scene& scene, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection, const MeshLodView& lod_view);
	void drawWorldGrid(const scene::Camera& camera, ITexture& scene_color, float spacing);
#endif

private:
	std::unique_ptr<GpuMeshCullingPass> gpu_mesh_culling_pass_;
	GpuMeshInstancePipelines gpu_mesh_pipelines_;
	ShadowDrawBatch shadow_draw_batch_;
	std::unique_ptr<DirectionalShadowPass> directional_shadow_pass_;
	std::unique_ptr<PointShadowPass> point_shadow_pass_;
	std::unique_ptr<IAmbientOcclusionPass> ambient_occlusion_pass_;
	std::unique_ptr<RadeonRaysScene> radeon_rays_scene_;
	bool radeon_rays_scene_initialized_ = false;
#ifndef BOREAL_DEPLOY
	uint64_t ray_trace_frame_ = 0;
#endif
	std::unique_ptr<DeferredLightingPass> deferred_lighting_pass_;
	std::unique_ptr<IGlobalIlluminationPass> global_illumination_pass_;
	std::unique_ptr<ScreenSpaceDepthPyramid> screen_space_depth_pyramid_;
	bool screen_space_depth_pyramid_initialized_ = false;
	std::unique_ptr<ScreenSpaceDepthPyramid> occlusion_depth_pyramid_;
	bool occlusion_depth_pyramid_initialized_ = false;
	std::unique_ptr<SoftwareGiPass> software_gi_pass_;
	bool software_gi_initialized_ = false;
	std::unique_ptr<ISkyPass> sky_pass_;
	std::unique_ptr<ScreenSpaceReflectionsPass> screen_space_reflections_pass_;
	std::unique_ptr<ForwardTranslucencyPass> forward_translucency_pass_;
	std::unique_ptr<PostprocessPass> postprocess_pass_;

	StaticMeshPipelines depth_prepass_pipelines_;
	StaticMeshPipelines masked_depth_prepass_pipelines_;
	StaticMeshPipelines foliage_depth_prepass_pipelines_;
	StaticMeshPipelines gbuffer_pipelines_;
	StaticMeshPipelines gbuffer_depth_write_pipelines_;
	StaticMeshPipelines foliage_gbuffer_pipelines_;
	StaticMeshPipelines foliage_gbuffer_depth_write_pipelines_;
	StaticMeshPipelines terrain_gbuffer_pipelines_;
	StaticMeshPipelines terrain_gbuffer_depth_write_pipelines_;

	ITexture* depth_texture_ = nullptr;
	ITexture* gbuffer_base_color_ = nullptr;
	ITexture* gbuffer_normal_ = nullptr;
	ITexture* gbuffer_material_ = nullptr;
	ITexture* gbuffer_motion_ = nullptr;
	ITexture* gbuffer_emissive_ = nullptr;
	ITexture* gbuffer_specular_ = nullptr;
	ITexture* gbuffer_geometric_normal_ = nullptr;
	ITexture* scene_lighting_hdr_ = nullptr;
	ITexture* default_white_texture_ = nullptr;
	ITexture* default_black_texture_ = nullptr;
	ITexture* default_black_cube_ = nullptr;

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
	StaticMeshPipelines picking_pipelines_;
	ITexture* picking_target_ = nullptr;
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
