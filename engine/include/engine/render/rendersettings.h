#pragma once

#include "../../../shaders/shared/debug_views.hlsli"

#include <engine/render/raytracing.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>


namespace scene { class StaticMeshActor; }


namespace render {

#ifndef BOREAL_DEPLOY
struct DebugRenderViewEntry
{
	const char* label;
	EDebugRenderView mode;
	const char* section = nullptr;
	const char* hint = nullptr;
};

inline constexpr DebugRenderViewEntry kDebugRenderViews[] = {
	{ "Final", EDebugRenderView::kFinal },
	{ "HDR Lighting (Clipped)", EDebugRenderView::kLightingHDR },
	{ "Depth", EDebugRenderView::kDepth, "G-Buffer", "Logarithmic view depth. Near surfaces are bright." },
	{ "Base Color", EDebugRenderView::kAlbedo },
	{ "World Normal", EDebugRenderView::kWorldNormal },
	{ "Geometric Normal", EDebugRenderView::kGeometricNormal },
	{ "Roughness", EDebugRenderView::kRoughness },
	{ "Filtered Roughness", EDebugRenderView::kFilteredRoughness },
	{ "Metallic", EDebugRenderView::kMetallic },
	{ "Specular", EDebugRenderView::kMaterialSpecular, nullptr, "Stored material specular RGB, before lighting." },
	{ "Emissive", EDebugRenderView::kEmissive },
	{ "Material Occlusion", EDebugRenderView::kMaterialOcclusion },
	{ "Motion Vectors", EDebugRenderView::kMotionVectors },
	{ "Ambient Occlusion", EDebugRenderView::kAmbientOcclusion, "Occlusion and Shadows" },
	{ "Directional Shadow Map", EDebugRenderView::kShadowMap },
	{ "CSM Visibility", EDebugRenderView::kShadowVisibility },
	{ "Direct Only", EDebugRenderView::kDirectOnly, "Direct Lighting" },
	{ "Diffuse Sky Raw", EDebugRenderView::kDiffuseSkyRaw, nullptr, "Traced sky before RELAX and material response. Requires Diffuse Sky HDR." },
	{ "Diffuse Sky HDR", EDebugRenderView::kDiffuseSkyHdr, nullptr, "Sky irradiance after the configured sky filter, before material response." },
	{ "Diffuse IBL Only", EDebugRenderView::kDiffuseIblOnly, nullptr, "Direct sky light including intensity and material response." },
	{ "Software GI Raw", EDebugRenderView::kSoftwareGiRaw, "Indirect Diffuse", "Current frame before denoising with the receiver material." },
	{ "SSGI Raw", EDebugRenderView::kSsgiRaw },
	{ "Sky Bounce Only", EDebugRenderView::kSoftwareGiSkyBounce },
	{ "Indirect Only", EDebugRenderView::kIndirectOnly, nullptr, "Resolved contribution of the selected GI method." },
	{ "SSR Hits", EDebugRenderView::kScreenSpaceReflectionHits, "Reflections" },
	{ "SSR Color", EDebugRenderView::kScreenSpaceReflectionColor },
	{ "Reflection Sources", EDebugRenderView::kReflectionSources },
	{ "Indirect Specular Contribution", EDebugRenderView::kSoftwareSpecularContribution },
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
	std::vector<size_t> selected_actors;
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

enum class ETaaImplementation
{
	kRaster,
	kCompute,
};

inline constexpr uint32_t kMinSsaoSampleCount = 8;
inline constexpr uint32_t kMaxSsaoSampleCount = 32;

inline constexpr uint32_t kMinSsgiRayCount = 4;
inline constexpr uint32_t kDefaultSsgiRayCount = 8;
inline constexpr uint32_t kMaxSsgiRayCount = 32;
inline constexpr float kMinSkyTraceDistance = 1.f;
inline constexpr float kMaxSkyTraceDistance = 500.f;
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
inline constexpr uint32_t kAutoSsrStepCount = 0;
inline constexpr uint32_t kMinSsrStepCount = 16;
inline constexpr uint32_t kDefaultSsrStepCount = 128;
inline constexpr uint32_t kMaxSsrStepCount = 256;

inline constexpr bool isValidSsrStepCount(uint32_t steps)
{
	return steps == kAutoSsrStepCount || (steps >= kMinSsrStepCount && steps <= kMaxSsrStepCount);
}

inline constexpr float kMinSsrTraceDistance = 0.05f;
inline constexpr float kDefaultSsrTraceDistance = 3.2f;
inline constexpr float kMaxSsrTraceDistance = 20.0f;

inline constexpr float kMinExposureAdaptationRate = 0.1f;
inline constexpr float kMaxExposureAdaptationRate = 10.0f;
inline constexpr float kDefaultExposureBrightenRate = 1.0f;
inline constexpr float kDefaultExposureDarkenRate = 3.0f;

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

constexpr uint32_t getSoftwareGiPixelTraceDivisor(ESoftwareGiPixelResolution resolution)
{
	switch (resolution)
	{
		case ESoftwareGiPixelResolution::kHalf: return 2;
		case ESoftwareGiPixelResolution::kQuarter: return 4;
		default: return 1;
	}
}

constexpr std::array<uint32_t, 2> getSoftwareGiPixelTraceSize(uint32_t width, uint32_t height, ESoftwareGiPixelResolution resolution)
{
	if (resolution == ESoftwareGiPixelResolution::k1080p)
	{
		return { kSoftwareGiMaxTraceWidth, kSoftwareGiMaxTraceHeight };
	}
	const uint32_t divisor = getSoftwareGiPixelTraceDivisor(resolution);
	return { (std::min(width, kSoftwareGiMaxTraceWidth) + divisor - 1) / divisor,
		(std::min(height, kSoftwareGiMaxTraceHeight) + divisor - 1) / divisor };
}

struct DirectLightingSettings
{
	bool enabled = true;
	bool tiled_point_lights = true;
};

enum class EDirectionalFilterLimit { kHard, kPcf, kScene };

struct ShadowSettings
{
	EDirectionalFilterLimit directional_filter_limit = EDirectionalFilterLimit::kScene;
	bool directional = true;
	bool point = true;
	uint32_t point_strength_percent = kMaxPointShadowStrengthPercent;
	bool point_filtering = true;
	bool point_pcss = true;
};

struct AmbientOcclusionSettings
{
	bool enabled = true;
	bool blur = true;
	float ssao_radius = 0.22f;
	float ssao_power = 2.3f;
	uint32_t ssao_sample_count = kMaxSsaoSampleCount;
	float xegtao_radius = 0.20f;
	uint32_t xegtao_quality = 2;
	EXeGtaoDenoise xegtao_denoise = EXeGtaoDenoise::kNrdRelax;
	XeGtaoTuning xegtao_tuning;
	EScreenSpaceNoisePattern ssao_noise_pattern = EScreenSpaceNoisePattern::kIgn;
};

struct IndirectDiffuseSettings
{
	bool enabled = true;
	bool ssgi = true;
	bool software_gi = true;
	bool ssgi_fallback = false;
	bool reproject_hits = false;
	bool sky_bounce = true;
	bool merge_sky_bounces = true;
	bool brdf_bounces = false;
	uint32_t rays_per_pixel = kSoftwareGiMinRaysPerPixel;
	uint32_t bounces = 1;
	ESoftwareGiPixelResolution resolution = ESoftwareGiPixelResolution::kFull;
	ESoftwareGiDenoiser denoiser = ESoftwareGiDenoiser::kReblur;
	bool sky_visibility = true;
	bool sky_nrd_relax = true;
	float sky_trace_distance = 200.0f;
	EScreenSpaceNoisePattern ssgi_noise_pattern = EScreenSpaceNoisePattern::kIgn;
	ESsgiTraceMethod ssgi_trace_method = ESsgiTraceMethod::kLinear;
	bool ssgi_temporal = true;
	uint32_t ssgi_ray_count = kDefaultSsgiRayCount;
	float ssgi_max_trace_distance = kDefaultSsgiTraceDistance;

	// Screen tracing can replace the first diffuse hit only for single-hit paths with sky lighting.
	bool requestsScreenReuse() const { return software_gi && ssgi_fallback && sky_bounce; }
	bool usesScreenReuse() const { return requestsScreenReuse() && bounces == 1; }
	bool usesBrdfBounces() const { return enabled && software_gi && brdf_bounces && bounces > 1; }
};

struct IndirectSpecularSettings
{
	bool ssr = true;
	bool software_specular = true;
	bool ssr_fallback = true;
	ESoftwareGiPixelResolution resolution = ESoftwareGiPixelResolution::kFull;
	bool anti_aliasing = true;
	EScreenSpaceNoisePattern ssr_noise_pattern = EScreenSpaceNoisePattern::kIgn;
	ESsgiTraceMethod ssr_trace_method = ESsgiTraceMethod::kLinear;
	uint32_t ssr_step_count = kDefaultSsrStepCount;
	float ssr_max_trace_distance = kDefaultSsrTraceDistance;
};

struct RayTracingSettings
{
	bool hit_lighting_cache = true;
	bool sun_csm = true;
	bool sky_bounce_cache = true;
	ERayCompactionMode compaction = ERayCompactionMode::kAnyHit;
	ERaySortingMode sorting = ERaySortingMode::kDisabled;
	bool pair_gi_specular_primary_rays = false;
	bool pair_gi_specular_shadows = false;
	ERayTracingGeometryLod geometry_lod = ERayTracingGeometryLod::kHigh;
	ERayTracingBvhMode bvh_mode = ERayTracingBvhMode::kSpatialSharedWide;
	uint32_t cluster_triangles = kDefaultRayTracingClusterTriangles;
	uint32_t leaf_triangles = 1;
};

struct GeometrySettings
{
	float lod_error_pixels = 1.0f;
	bool gpu_mesh_culling = true;
	bool gpu_occlusion_culling = true;
	bool gpu_sorting = true;
	bool depth_prepass = true;
	bool gbuffer = true;
	bool sky = true;
	bool forward_translucency = true;
};

struct AntiAliasingSettings
{
	bool taa = false;
	bool taa_jitter = true;
	ETaaDebugView taa_debug_view = ETaaDebugView::kOff;
	bool fxaa = true;
	uint32_t fxaa_search_steps = 8;
};

struct ExposureSettings
{
	bool enabled = true;
	bool automatic = false;
	float ev = 0.0f;
	float brighten_rate = kDefaultExposureBrightenRate;
	float darken_rate = kDefaultExposureDarkenRate;
};

struct ToneMappingSettings
{
	bool enabled = true;
};

struct PostprocessSettings
{
	bool enabled = true;
	AntiAliasingSettings anti_aliasing;
	ExposureSettings exposure;
	ToneMappingSettings tone_mapping;

	bool isFxaaActive() const
	{
		return enabled && anti_aliasing.fxaa && tone_mapping.enabled;
	}

	bool isAutoExposureActive() const
	{
		return enabled && exposure.enabled && exposure.automatic && tone_mapping.enabled;
	}
};

// One independent NRD history per signal and method. Radii are in pixels.
struct NrdTuning
{
	uint32_t history = 30;
	uint32_t fast_history = 6;
	uint32_t history_fix = 3;
	float clamp_sigma = 2.f;
	float prepass_radius = 30.f;
	bool anti_firefly = false;

	// REBLUR
	uint32_t stabilization = 63;
	float firefly_scale = 2.f;
	float min_radius = 1.f;
	float max_radius = 30.f;
	float plane_distance = 0.02f;
	float min_hit_distance_weight = 0.1f;
	float lobe_angle_fraction = 0.15f;
	float antilag_sigma = 2.f;

	// RELAX
	uint32_t iterations = 5;
	float luminance = 2.f;
	float depth_threshold = 0.003f;
	float normal_power = 8.f;

	// Temporary caps for moving point lights and sun.
	bool responsive = true;
	uint32_t moving_history = 6;
	uint32_t moving_fast = 3;

	bool operator==(const NrdTuning&) const = default;
};


struct DenoisingSettings
{
	NrdTuning gi_reblur{ .fast_history = 12, .firefly_scale = 3.f, .antilag_sigma = 4.f };
	NrdTuning gi_relax;
	NrdTuning specular{ .prepass_radius = 50.f, .anti_firefly = true };
	NrdTuning sky{ .history = 12, .prepass_radius = 0.f, .iterations = 3 };
	NrdTuning ao{ .history = 12, .prepass_radius = 0.f, .iterations = 3 };
	uint32_t bilateral_samples = 64;
	uint32_t bilateral_moving_samples = 8;

	constexpr NrdTuning getGiReblurTuning(ESoftwareGiPixelResolution resolution) const
	{
		// NRD sees a full-sized rect inside the smaller texture. Keep the same screen footprint as Full.
		// The minimum radius stays in local texels to retain a reconstruction footprint after convergence.
		NrdTuning tuning = gi_reblur;
		const float divisor = static_cast<float>(getSoftwareGiPixelTraceDivisor(resolution));
		tuning.prepass_radius /= divisor;
		tuning.max_radius /= divisor;
		tuning.min_radius = std::min(tuning.min_radius, tuning.max_radius);
		return tuning;
	}
};


struct RenderPassSettings
{
	GeometrySettings geometry;
	DirectLightingSettings direct;
	ShadowSettings shadows;
	AmbientOcclusionSettings ambient_occlusion;
	IndirectDiffuseSettings indirect_diffuse;
	IndirectSpecularSettings indirect_specular;
	RayTracingSettings ray_tracing;
	DenoisingSettings denoising;
	PostprocessSettings postprocess;

	bool isTaaActive(EDebugRenderView view) const
	{
		const auto& aa = postprocess.anti_aliasing;
		return postprocess.enabled && aa.taa && !aa.fxaa && geometry.gbuffer && view == EDebugRenderView::kFinal;
	}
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

}  // namespace render
