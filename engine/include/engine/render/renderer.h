#pragma once

#include <engine/core/utility/utility.h>
#include <engine/render/interface/common.h>

#ifndef BOREAL_DEPLOY
#include <engine/math/matrix.h>
#include <engine/render/renderpassstatus.h>
#include <engine/render/passmapresources.h>
#include <engine/render/raytracestats.h>
#include <optional>
#include <span>
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <string>


namespace scene {
class Scene;
class Camera;
class StaticMeshActor;
}  // namespace scene

namespace render {
class IRenderDevice;
class ICommandList;
class IPipelineStateManager;
class ITexture;
class IBuffer;
}  // namespace render


namespace render {

enum class EShadingTechnique
{
	kDeferred = 0,
};

enum class EDebugRenderView : uint32_t
{
	kFinal = 0,
	kAlbedo = 1,
	kWorldNormal = 2,
	kLightingHDR = 3,
	kRoughness = 4,
	kMetallic = 5,
	kAmbientOcclusion = 6,
	kShadowMap = 7,
	kMotionVectors = 8,
	kScreenSpaceReflectionHits = 9,
	kScreenSpaceReflectionColor = 10,
	kDirectOnly = 11,
	kDiffuseIblOnly = 12,
	kShadowVisibility = 13,
	kIndirectOnly = 14,
	kSsgiRaw = 15,
	kRsmGather = 16,
	kRsmIndirect = 17,
	kRsmHistoryLength = 18,
	kSoftwareGiProbes = 19,
	kSoftwareGiSkyBounce = 20,
	kReflectionSources = 21,
	kSoftwareSpecularContribution = 22,
};

#ifndef BOREAL_DEPLOY
struct DebugRenderViewEntry
{
	const char* label;
	EDebugRenderView mode;
};

inline constexpr DebugRenderViewEntry kDebugRenderViews[] = {
	{ "Final", EDebugRenderView::kFinal },
	{ "G-buffer albedo", EDebugRenderView::kAlbedo },
	{ "G-buffer world normals", EDebugRenderView::kWorldNormal },
	{ "HDR lighting (clipped SDR)", EDebugRenderView::kLightingHDR },
	{ "Roughness", EDebugRenderView::kRoughness },
	{ "Metallic", EDebugRenderView::kMetallic },
	{ "Ambient Occlusion", EDebugRenderView::kAmbientOcclusion },
	{ "Directional Shadow Map", EDebugRenderView::kShadowMap },
	{ "Motion vectors", EDebugRenderView::kMotionVectors },
	{ "SSR hits", EDebugRenderView::kScreenSpaceReflectionHits },
	{ "SSR color", EDebugRenderView::kScreenSpaceReflectionColor },
	{ "Reflection Sources", EDebugRenderView::kReflectionSources },
	{ "Indirect Specular Contribution", EDebugRenderView::kSoftwareSpecularContribution },
	{ "Direct Only", EDebugRenderView::kDirectOnly },
	{ "Diffuse IBL Only", EDebugRenderView::kDiffuseIblOnly },
	{ "SSGI raw", EDebugRenderView::kSsgiRaw },
	{ "RSM Gather", EDebugRenderView::kRsmGather },
	{ "RSM History Length", EDebugRenderView::kRsmHistoryLength },
	{ "RSM Indirect", EDebugRenderView::kRsmIndirect },
	{ "Indirect Only", EDebugRenderView::kIndirectOnly },
	{ "Software GI Probes", EDebugRenderView::kSoftwareGiProbes },
	{ "Software GI Sky Bounce", EDebugRenderView::kSoftwareGiSkyBounce },
	{ "CSM Visibility", EDebugRenderView::kShadowVisibility },
};

struct ViewportRenderSettings
{
	EDebugRenderView debug_view = EDebugRenderView::kFinal;
	std::shared_ptr<scene::StaticMeshActor> isolated_actor;
	uint32_t isolated_node = UINT32_MAX;
	uint32_t pick_x = UINT32_MAX;
	uint32_t pick_y = UINT32_MAX;
	bool show_world_grid = false;
	float world_grid_spacing = 1.0f;
	std::shared_ptr<scene::StaticMeshActor> placement_preview;
};

struct ViewportPick
{
	std::shared_ptr<scene::StaticMeshActor> actor;
	uint32_t node = UINT32_MAX;
};
#endif


enum class ELightingModel : uint32_t
{
	kDiffuse = 0,
	kBlinnPhong = 1,
	kPBR = 2,
};

enum class EAmbientOcclusion
{
	kRaster,
	kCompute,
	kXeGtao,
};

enum class EDiffuseSkyVisibilityMethod
{
	kRadeonRays,
	kBrixelizer,
};

inline constexpr uint32_t kMaxBrixelizerSkyRayCount = 8;
inline constexpr float kMaxBrixelizerSkyDistance = 200.0f;
bool isBrixelizerSkyVisibilityAvailable();

enum class EXeGtaoDenoise : uint32_t
{
	kOff = 0,
	kSharp = 1,
	kMedium = 2,
	kSoft = 3,
	kNrdRelax,
};

struct XeGtaoTuning
{
	bool operator==(const XeGtaoTuning&) const = default;

	float radius_multiplier = 1.457f;
	float falloff_range = 0.615f;
	float sample_distribution_power = 2.0f;
	float thin_occluder_compensation = 0.0f;
	float final_power = 1.60f;
	float depth_mip_sampling_offset = 3.30f;
};

enum class EScreenSpaceNoisePattern : uint32_t
{
	kIgn = 0,
	kBlueNoise2D = 1,
};

enum class EPointRsmResolution : uint32_t
{
	k1080p = 0,
	kFull = 1,
	kHalf = 2,
	kQuarter = 4,
};

enum class EPointRsmUpdatePattern : uint32_t
{
	kFull = 0,
	kCheckerboard = 1,
	kTiles64x16 = 2,
};

enum class ETaaImplementation
{
	kRaster,
	kCompute,
};

enum class ETaaDebugView : uint32_t
{
	kOff,
	kHistoryWeight,
	kHistoryDecision,
};

inline constexpr uint32_t kMinSsaoSampleCount = 8;
inline constexpr uint32_t kMaxSsaoSampleCount = 32;

inline constexpr uint32_t kMinSsgiRayCount = 4;
inline constexpr uint32_t kDefaultSsgiRayCount = 8;
inline constexpr uint32_t kMaxSsgiRayCount = 32;
inline constexpr float kMinSsgiTraceDistance = 0.2f;
inline constexpr float kDefaultSsgiTraceDistance = 1.0f;
inline constexpr float kMaxSsgiTraceDistance = 3.0f;
inline constexpr float kMaxSsgiHierarchicalTraceDistance = 20.0f;

enum class ESsgiTraceMethod : uint32_t
{
	kLinear,
	kFidelityFxSssr,
};

constexpr float getSsgiMaxTraceDistance(ESsgiTraceMethod method)
{
	return method == ESsgiTraceMethod::kFidelityFxSssr ? kMaxSsgiHierarchicalTraceDistance : kMaxSsgiTraceDistance;
}
inline constexpr uint32_t kMaxPointShadowStrengthPercent = 100;
inline constexpr uint32_t kMinPointRsmSamplesPerLight = 8;
inline constexpr uint32_t kDefaultPointRsmSamplesPerLight = 16;
inline constexpr uint32_t kMaxPointRsmSamplesPerLight = 32;
inline constexpr uint32_t kMaxPointRsmLights = 8;
inline constexpr uint32_t kDefaultPointRsmLightCount = 2;

constexpr std::array<uint32_t, 2> getPointRsmGatherSize(uint32_t width, uint32_t height, EPointRsmResolution resolution)
{
	if (resolution == EPointRsmResolution::k1080p)
	{
		return { 1920, 1080 };
	}
	const uint32_t divisor = static_cast<uint32_t>(resolution);
	return { (width + divisor - 1) / divisor, (height + divisor - 1) / divisor };
}

constexpr uint32_t getPointRsmSamplesPerLight(uint32_t requested)
{
	return std::bit_floor(std::clamp(requested, kMinPointRsmSamplesPerLight, kMaxPointRsmSamplesPerLight));
}

inline constexpr uint32_t kAutoSsrStepCount = 0;
inline constexpr uint32_t kMinSsrStepCount = 16;
inline constexpr uint32_t kDefaultSsrStepCount = 128;
inline constexpr uint32_t kMaxSsrStepCount = 256;
inline constexpr float kMinSsrTraceDistance = 0.05f;
inline constexpr float kDefaultSsrTraceDistance = 3.2f;
inline constexpr float kMaxSsrTraceDistance = 20.0f;

inline constexpr float kMinExposureAdaptationRate = 0.1f;
inline constexpr float kMaxExposureAdaptationRate = 10.0f;
inline constexpr float kDefaultExposureBrightenRate = 1.0f;
inline constexpr float kDefaultExposureDarkenRate = 3.0f;

inline constexpr uint32_t kSoftwareGiDefaultRaysPerProbe = 96;
inline constexpr uint32_t kSoftwareGiRayBudgets[] = { kSoftwareGiDefaultRaysPerProbe, 192, 384 };
inline constexpr uint32_t kSoftwareGiMinRaysPerPixel = 1;
inline constexpr uint32_t kSoftwareGiMaxRaysPerPixel = 16;
inline constexpr uint32_t kSoftwareGiMinDiffuseBounces = 1;
inline constexpr uint32_t kSoftwareGiMaxDiffuseBounces = 6;
inline constexpr uint32_t kSoftwareGiMaxTraceWidth = 1920;
inline constexpr uint32_t kSoftwareGiMaxTraceHeight = 1080;

enum class ESoftwareGiPixelResolution : uint32_t
{
	k1080p = 0,
	kQuarter = 4,
	kHalf = 2,
	kFull = 1,
	kAdaptive = 8,
	kAdaptive4x4 = 16,
};

enum class ERayTracingGeometryLod : uint32_t
{
	kHigh = 0,
	kMedium = 1,
	kLow = 2,
};

enum class ERayTracingBvhMode : uint32_t
{
	kFlat = 0,
	kMeshInstances,
	kSpatialClusters,
	kWide4,
	kWide8,
	kCompressedWide4
};

inline constexpr uint32_t kRayTracingClusterTriangleCounts[] = { 65536, 131072, 262144, 524288, 1048576 };
inline constexpr uint32_t kDefaultRayTracingClusterTriangles = 524288;

enum class ESoftwareGiDenoiser : uint32_t
{
	kTemporalBilateral = 0,
	kReblur = 1,
	kRelax = 2,
};

constexpr uint32_t getAdaptiveRayBlockSize(ESoftwareGiPixelResolution resolution)
{
	switch (resolution)
	{
	case ESoftwareGiPixelResolution::kAdaptive: return 2;
	case ESoftwareGiPixelResolution::kAdaptive4x4: return 4;
	default: return 1;
	}
}

constexpr std::array<uint32_t, 2> getSoftwareGiPixelTraceSize(uint32_t width, uint32_t height, ESoftwareGiPixelResolution resolution)
{
	if (resolution == ESoftwareGiPixelResolution::k1080p)
	{
		return { kSoftwareGiMaxTraceWidth, kSoftwareGiMaxTraceHeight };
	}
	const uint32_t divisor = getAdaptiveRayBlockSize(resolution) > 1 ? 1u : static_cast<uint32_t>(resolution);
	return { (std::min(width, kSoftwareGiMaxTraceWidth) + divisor - 1) / divisor,
		(std::min(height, kSoftwareGiMaxTraceHeight) + divisor - 1) / divisor };
}

struct RenderPassSettings
{
	bool gpu_mesh_culling = true;
	bool gpu_occlusion_culling = true;
	bool gpu_sorting = true;
	bool depth_prepass = true;
	bool gbuffer = true;
	bool directional_shadows = true;
	bool point_shadows = true;
	bool ambient_occlusion = true;
	bool ambient_occlusion_blur = true;
	bool deferred_lighting = true;
	bool global_illumination = true;
	bool screen_space_global_illumination = true;
	bool software_gi = true;
	bool software_gi_trace_pixels = true;
	bool software_gi_ssgi_fallback = false;
	bool software_gi_reproject_hits = false;
	bool software_gi_hit_lighting_cache = true;
	bool software_gi_sky_bounce = true;
	bool software_gi_merge_sky_bounces = true;
	bool software_gi_sun_csm = false;
	bool software_gi_sky_bounce_cache = true;
	bool pair_gi_specular_primary_rays = false;
	bool pair_gi_specular_bounces = false;
	bool pair_gi_specular_shadows = false;
	ERayCompactionMode ray_compaction = ERayCompactionMode::kDisabled;
	ERaySortingMode ray_sorting = ERaySortingMode::kDisabled;
	ERayTracingGeometryLod ray_tracing_geometry_lod = ERayTracingGeometryLod::kHigh;
	ERayTracingBvhMode ray_tracing_bvh_mode = ERayTracingBvhMode::kFlat;
	uint32_t ray_tracing_cluster_triangles = kDefaultRayTracingClusterTriangles;
	bool ray_tracing_static_fast_path = true;
	bool ray_tracing_packed_bvh = false;
	bool ray_tracing_prune_pending = false;
	bool reuse_shadow_visibility = false;
	uint32_t software_gi_rays_per_probe = kSoftwareGiDefaultRaysPerProbe;
	uint32_t software_gi_rays_per_pixel = kSoftwareGiMinRaysPerPixel;
	uint32_t software_gi_diffuse_bounces = 1;
	ESoftwareGiPixelResolution software_gi_pixel_resolution = ESoftwareGiPixelResolution::kFull;
	ESoftwareGiDenoiser software_gi_pixel_denoiser = ESoftwareGiDenoiser::kReblur;
	bool point_light_rsm = true;
	bool point_rsm_full_resolution = false;
	bool point_rsm_visibility = true;
	bool point_rsm_use_reblur = true;
	bool point_rsm_temporal = true;
	EPointRsmResolution point_rsm_resolution = EPointRsmResolution::k1080p;
	EPointRsmUpdatePattern point_rsm_update_pattern = EPointRsmUpdatePattern::kFull;
	bool specular_anti_aliasing = true;
	bool diffuse_ibl_sky_visibility = true;
	EDiffuseSkyVisibilityMethod diffuse_ibl_sky_method = EDiffuseSkyVisibilityMethod::kRadeonRays;
	bool diffuse_ibl_sky_nrd_relax = true;
	uint32_t diffuse_ibl_sky_rays_per_pixel = 4;
	float diffuse_ibl_sky_trace_distance = 200.0f;
	bool tiled_point_lights = true;
	bool sky = true;
	bool screen_space_reflections = true;
	bool software_specular_reflections = true;
	bool software_specular_ssr_fallback = true;
	ESoftwareGiPixelResolution software_specular_resolution = ESoftwareGiPixelResolution::kFull;
	bool forward_translucency = true;
	bool postprocess = true;
	bool taa = false;
	bool taa_jitter = true;
	ETaaDebugView taa_debug_view = ETaaDebugView::kOff;
	bool exposure = true;
	bool auto_exposure = false;
	bool tone_mapping = true;
	bool fxaa = true;
	float exposure_ev = 0.0f;
	float exposure_brighten_rate = kDefaultExposureBrightenRate;
	float exposure_darken_rate = kDefaultExposureDarkenRate;
	uint32_t point_shadow_strength_percent = kMaxPointShadowStrengthPercent;
	bool point_shadow_filtering = true;
	bool point_shadow_pcss = true;
	uint32_t point_rsm_samples_per_light = kDefaultPointRsmSamplesPerLight;
	uint32_t point_rsm_light_count = kDefaultPointRsmLightCount;
	float ssao_radius = 0.22f;
	float ssao_power = 2.3f;
	uint32_t ssao_sample_count = kMaxSsaoSampleCount;
	float xegtao_radius = 0.20f;
	uint32_t xegtao_quality = 2;
	EXeGtaoDenoise xegtao_denoise = EXeGtaoDenoise::kNrdRelax;
	XeGtaoTuning xegtao_tuning;
	EScreenSpaceNoisePattern ssao_noise_pattern = EScreenSpaceNoisePattern::kIgn;
	EScreenSpaceNoisePattern ssgi_noise_pattern = EScreenSpaceNoisePattern::kIgn;
	ESsgiTraceMethod ssgi_trace_method = ESsgiTraceMethod::kLinear;
	bool ssgi_temporal = true;
	bool ssgi_rsm_hybrid = true;
	uint32_t ssgi_ray_count = kDefaultSsgiRayCount;
	float ssgi_max_trace_distance = kDefaultSsgiTraceDistance;
	EScreenSpaceNoisePattern ssr_noise_pattern = EScreenSpaceNoisePattern::kIgn;
	ESsgiTraceMethod ssr_trace_method = ESsgiTraceMethod::kLinear;
	uint32_t ssr_step_count = kDefaultSsrStepCount;
	float ssr_max_trace_distance = kDefaultSsrTraceDistance;
};

struct RenderSettings
{
	uint32_t render_width = 0;
	uint32_t render_height = 0;
	EDebugRenderView debug_view = EDebugRenderView::kFinal;
	ELightingModel lighting_model = ELightingModel::kPBR;
	EAmbientOcclusion ambient_occlusion = EAmbientOcclusion::kXeGtao;
	ETaaImplementation taa_implementation = ETaaImplementation::kRaster;
	RenderPassSettings passes;
};


enum class ERenderOutput
{
	kBackBuffer,
	kTexture,
};


#ifndef BOREAL_DEPLOY
struct GpuMeshCullingStats
{
	uint32_t total_instances = 0;
	uint32_t visible_instances = 0;
	uint32_t occluded_instances = 0;
};


struct PointLightCullingStats
{
	uint32_t checked_lights = 0;
	uint32_t lights_in_tiles = 0;
};





struct DirectionalShadowVolume
{
	math::Matrix4x4 view_projection;
	float split_far = 0.0f;
};
#endif


class IRenderer : public utility::NonCopyable
{
public:
	template<EShadingTechnique shading_technique>
	static std::unique_ptr<IRenderer> create(IRenderDevice& render_device, const RenderSettings& render_settings);

	virtual void render(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
		ERenderOutput output = ERenderOutput::kBackBuffer, float delta_seconds = 1.0f / 60.0f) = 0;

	const RenderSettings& getRenderSettings() const { return render_settings_; }
	void setDebugView(EDebugRenderView view)
	{
		render_settings_.debug_view = view;
#ifndef BOREAL_DEPLOY
		pass_resource_preview_ = EPassMapResource::kNone;
#endif
	}

	void setLightingModel(ELightingModel model) { render_settings_.lighting_model = model; }
	void setPassSettings(const RenderPassSettings& passes) { render_settings_.passes = passes; }

	// Returns the graphics queue fence, or zero when no model resources need uploading.
	virtual FenceValue prepareSceneResources(const scene::Scene& scene) = 0;
	virtual bool hasModelResources(const std::string& path) const = 0;
	virtual void setAmbientOcclusion(EAmbientOcclusion implementation) = 0;
	virtual void setTaaImplementation(ETaaImplementation implementation) = 0;
	virtual void invalidateMotionHistory() = 0;
	virtual void invalidateExposureHistory() = 0;
	virtual void resize(uint32_t width, uint32_t height) = 0;
#ifndef BOREAL_DEPLOY
	virtual std::span<const DirectionalShadowVolume> getDirectionalShadowVolumes() const = 0;
	virtual std::optional<GpuMeshCullingStats> getGpuMeshCullingStats() const = 0;
	virtual std::optional<PointLightCullingStats> getPointLightCullingStats() const = 0;
	virtual std::optional<RayTraceStats> getRayTraceStats() const = 0;
	void setRayTraceStatsEnabled(bool enabled) { ray_trace_stats_enabled_ = enabled; }
	virtual const RenderPassFrameStatus& getPassFrameStatus() const = 0;
	virtual const PassMapResourceInfos& getPassMapResourceInfos() const = 0;
	virtual const PassMapFrameGraph& getPassMapFrameGraph() const = 0;
	EPassMapResource getPassResourcePreview() const { return pass_resource_preview_; }

	void setPassResourcePreview(EPassMapResource resource)
	{
		setDebugView(EDebugRenderView::kFinal);
		pass_resource_preview_ = resource;
	}
	virtual ViewportPick renderViewport(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
		const ViewportRenderSettings& settings, float delta_seconds = 1.0f / 60.0f) = 0;
#endif

	virtual ~IRenderer();

protected:
	IRenderer(IRenderDevice& render_device, const RenderSettings& render_settings);

	IRenderDevice& getRenderDevice() { return render_device_; }
	const IRenderDevice& getRenderDevice() const { return render_device_; }

protected:
	RenderSettings render_settings_;
	IRenderDevice& render_device_;
	IPipelineStateManager& pipeline_state_manager_;

#ifndef BOREAL_DEPLOY
	bool ray_trace_stats_enabled_ = false;

private:
	EPassMapResource pass_resource_preview_ = EPassMapResource::kNone;
#endif
};

}  // namespace render
