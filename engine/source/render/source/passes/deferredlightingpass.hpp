#pragma once

#include "shadows/pointshadowpass.hpp"
#include "gi/radeonraysscene.hpp"
#include "interface/common.h"

#ifndef BOREAL_DEPLOY
#include "renderer.h"
#endif

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>


namespace scene {
class Camera;
class Scene;
struct PointLight;
}  // namespace scene


namespace render {

class FrameTargetResize;
class DiffuseSkyRadeonRays;
class RadeonRaysScene;
class IBuffer;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
class PointLightCullingPass;
class DiffuseSkyBrixelizer;
enum class EDebugRenderView : uint32_t;
enum class ELightingModel : uint32_t;
struct RenderPassSettings;
struct PointLightConstants;
struct StaticMeshDraw;
struct MeshMotionFrame;


struct DiffuseSkyResult
{
	const ITexture* texture = nullptr;
	SharedPrimaryRays primary;
};


struct DeferredLightingInputs
{
	ITexture& depth;
	const ITexture& albedo;
	const ITexture& world_normal;
	const ITexture& material;
	const ITexture& geometric_normal;
	const ITexture& emissive;
	const ITexture& specular;
	const ITexture& ambient_occlusion;
	const ITexture& shadow_visibility;
	const ITexture& white_fallback;
	const ITexture& black_cube_fallback;
	const ITexture* diffuse_irradiance;
	DiffuseSkyResult diffuse_sky;
	const ITexture* specular_radiance;
	const ITexture* specular_brdf_lut;
	const PointShadowMaps& point_shadow_maps;
	std::span<const uint32_t> rsm_light_indices;
};


class DeferredLightingPass
{
public:
	static std::unique_ptr<DeferredLightingPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	const ITexture& getSpecularIbl() const { return *specular_ibl_; }
	const ITexture& getSpecularResponse() const { return *specular_response_; }
	const ITexture& getSsgiSourceLighting() const { return *ssgi_source_lighting_; }
	const ITexture* getRsmSourceLighting() const { return rsm_source_lighting_; }
#ifndef BOREAL_DEPLOY
	std::optional<PointLightCullingStats> getPointLightCullingStats() const;
	ERenderPassStatus getPointLightCullingStatus() const { return point_light_culling_status_; }
	ERenderPassStatus getPointLightSortStatus() const { return point_light_sort_status_; }
	const IBuffer* getPointLightTileMasks() const { return point_light_tile_masks_; }
#endif

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void allocateRsmSourceLighting(uint32_t width, uint32_t height, FrameTargetResize& targets);
	DiffuseSkyResult traceDiffuseSky(const scene::Camera& camera, ITexture& depth, const ITexture& normal,
		const ITexture& geometric_normal, const ITexture& radiance, std::span<const StaticMeshDraw> draws,
		uint64_t geometry_version, uint64_t mesh_snapshot, const ITexture& motion, const MeshMotionFrame& motion_frame,
		const RenderPassSettings& passes, RadeonRaysScene* ray_scene, bool share_primary, bool screen_trace, const ITexture* depth_pyramid,
		const PairedPrimaryRays& paired);
	void execute(const scene::Scene& scene, const scene::Camera& camera, ELightingModel lighting_model,
		const DeferredLightingInputs& inputs, ITexture& lighting_target, const RenderPassSettings& passes, bool output_specular,
		bool output_ssgi_source, EDebugRenderView debug_view);
	void recordSubmission(FenceValue fence);
	~DeferredLightingPass();

private:
	struct PipelineStates
	{
		IPipelineState& lighting;
		IPipelineState& lighting_ssgi;
		IPipelineState& reflection;
		IPipelineState& reflection_ssgi;
		IPipelineState& lighting_hybrid;
		IPipelineState& reflection_hybrid;
	};

	DeferredLightingPass(IRenderDevice& render_device, const PipelineStates& pipelines);
	const IBuffer& sortPointLights(const IBuffer& lights, const math::Vector3& eye,
		std::span<const scene::PointLight> scene_lights, uint32_t count, bool use_gpu);

private:
	IRenderDevice& render_device_;
	PipelineStates pipelines_;
	std::array<IBuffer*, kBackBufferCount> lighting_buffers_{};
	std::array<IBuffer*, kBackBufferCount> point_light_buffers_{};
	std::array<IBuffer*, kBackBufferCount> point_light_index_buffers_{};
	std::array<IBuffer*, kBackBufferCount> gpu_point_light_index_buffers_{};
	IPipelineState* point_light_sort_pipeline_ = nullptr;
	std::unique_ptr<PointLightCullingPass> point_light_culling_pass_;
	IBuffer* point_tile_fallback_ = nullptr;
	std::vector<PointLightConstants> point_lights_;
	std::vector<PointLightConstants> uploaded_point_lights_;
	std::vector<uint32_t> fallback_point_light_order_;
	std::array<FenceValue, kBackBufferCount> lighting_fences_{};
	std::array<FenceValue, kBackBufferCount> point_light_fences_{};
	uint32_t lighting_slot_ = 0;
	uint32_t point_light_slot_ = 0;
	ITexture* specular_ibl_ = nullptr;
	ITexture* specular_response_ = nullptr;
	ITexture* ssgi_source_lighting_ = nullptr;
	ITexture* rsm_source_lighting_ = nullptr;
	ITexture* sky_irradiance_ = nullptr;
	std::unique_ptr<DiffuseSkyRadeonRays> sky_radeon_rays_;
	std::unique_ptr<DiffuseSkyBrixelizer> sky_brixelizer_;
	bool sky_radeon_rays_initialized_ = false;
	bool sky_radeon_rays_fallback_reported_ = false;
	bool sky_brixelizer_initialized_ = false;
	bool sky_brixelizer_fallback_reported_ = false;
#ifndef BOREAL_DEPLOY
	ERenderPassStatus point_light_culling_status_ = ERenderPassStatus::kPending;
	ERenderPassStatus point_light_sort_status_ = ERenderPassStatus::kPending;
	const IBuffer* point_light_tile_masks_ = nullptr;
#endif
};

}  // namespace render
