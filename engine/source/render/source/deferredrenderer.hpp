#pragma once

#include "passes/forwardtranslucencypass.hpp"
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
class IFogPass;
class IAmbientOcclusionPass;
class DirectionalShadowPass;
class PointShadowPass;
class GpuMeshCullingPass;
class PointReflectiveShadowMapPass;
class PostprocessPass;
class DeferredLightingPass;
class ScreenSpaceGlobalIlluminationPass;
class ScreenSpaceReflectionsPass;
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
	ViewportPick renderViewport(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
		const ViewportRenderSettings& settings, float delta_seconds = 1.0f / 60.0f) override;
#endif

	~DeferredRenderer() override;

private:
	DeferredRenderer(IRenderDevice& render_device, const RenderSettings& render_settings);

	bool initTextures();
	void allocateResizableTextures(uint32_t width, uint32_t height, FrameTargetResize& targets);
	bool initPipelineStates();

	void depthPrepass(std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection, const GpuMeshCullingOutput* gpu_meshes);
	void gBufferPass(std::span<const StaticMeshDraw> meshes, std::span<const StaticMeshDraw> terrain,
		const TerrainMeshes& layers, const math::Matrix4x4& view_projection, const GpuMeshCullingOutput* gpu_meshes);
#ifndef BOREAL_DEPLOY
	void pickMesh(const scene::Scene& scene, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection);
	void drawWorldGrid(const scene::Camera& camera, ITexture& scene_color, float spacing);
#endif

private:
	std::unique_ptr<GpuMeshCullingPass> gpu_mesh_culling_pass_;
	GpuMeshInstancePipelines gpu_mesh_pipelines_;
	std::unique_ptr<DirectionalShadowPass> directional_shadow_pass_;
	std::unique_ptr<PointShadowPass> point_shadow_pass_;
	std::unique_ptr<PointReflectiveShadowMapPass> point_rsm_pass_;
	std::unique_ptr<IAmbientOcclusionPass> ambient_occlusion_pass_;
	std::unique_ptr<DeferredLightingPass> deferred_lighting_pass_;
	std::unique_ptr<ScreenSpaceGlobalIlluminationPass> screen_space_global_illumination_pass_;
	std::unique_ptr<ISkyPass> sky_pass_;
	std::unique_ptr<ScreenSpaceReflectionsPass> screen_space_reflections_pass_;
	std::unique_ptr<IFogPass> fog_pass_;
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
	ITexture* default_black_cube_ = nullptr;

	math::Matrix4x4 previous_view_projection_{};
	ActorWorldTransforms previous_actor_transforms_;
	std::vector<uint32_t> point_light_order_;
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
	ViewportPick pick_result_;
	uint32_t pick_x_ = UINT32_MAX;
	uint32_t pick_y_ = UINT32_MAX;
	std::weak_ptr<scene::StaticMeshActor> isolated_actor_;
	uint32_t isolated_node_ = UINT32_MAX;
	std::shared_ptr<scene::StaticMeshActor> placement_preview_;
	bool previous_viewport_had_placement_preview_ = false;
	EDebugRenderView previous_viewport_debug_view_ = EDebugRenderView::kFinal;
	float viewport_grid_spacing_ = 0.0f;
	float previous_viewport_grid_spacing_ = 0.0f;
#endif

	std::unique_ptr<EnvironmentLightingCache> environment_lighting_cache_;
	std::unique_ptr<RenderMeshCache> render_mesh_cache_;
};

}  // namespace render
