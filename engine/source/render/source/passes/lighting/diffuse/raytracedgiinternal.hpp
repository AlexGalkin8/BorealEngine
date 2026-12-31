#pragma once

#include "../../../../../../shaders/shared/pixel_gi.hlsli"

#include "interface/gpuresourcemanager.h"
#include "raytracedgi.hpp"
#include "tracingcache.hpp"
#include "raytracing/raybatch.hpp"
#include "interface/commandlist.h"
#include "raytracing/raytracingscene.hpp"
#include "passes/geometry/meshdecalpass.hpp"
#include "passes/lighting/shadows/directionalshadowpass.hpp"

#include <engine/render/renderer.h>

#include <initializer_list>


namespace render {

namespace pixelgi {

static_assert(sizeof(FrameConstants) == 59 * sizeof(uint32_t));
static_assert(sizeof(PixelLightingConstants) == 38 * sizeof(uint32_t));
static_assert(sizeof(BounceLightingConstants) == 27 * sizeof(uint32_t));
static_assert(kRayBatchSize <= kBrdfFollowerBit);
static_assert(sizeof(BounceRayConstants) == 8 * sizeof(uint32_t));
static_assert(sizeof(SunShadowConstants) == 55 * sizeof(uint32_t));
static_assert(sizeof(SkyBounceRayConstants) == 12 * sizeof(uint32_t));

inline constexpr uint32_t kSkySamplesPerHit = 4;

using State = EResourceState;

enum class LightingPass
{
	kNone,
	kGenerateBounce,
	kGenerateBrdfBounce,
	kGenerateBrdfHit,
	kGenerateSharedBounce,
	kPrimary,
	kPrimaryWithBounces,
	kBounce,
	kContinueBrdf,
	kContinueBrdfSky,
};

// Append the grid after the path's existing root tables. Zero means this kernel never reads a material.
constexpr uint32_t meshDecalSlot(LightingPass pass, bool cache)
{
	switch (pass)
	{
	case LightingPass::kGenerateBrdfBounce:
	case LightingPass::kGenerateBrdfHit: return 3;
	case LightingPass::kBounce: return 4;
	case LightingPass::kContinueBrdf:
	case LightingPass::kContinueBrdfSky: return 5;
	case LightingPass::kPrimary: return cache ? 5 : 4;
	case LightingPass::kPrimaryWithBounces: return cache ? 6 : 5;
	default: return 0;
	}
}

}  // namespace pixelgi


struct RayTracedGi::Buffers
{
	explicit Buffers(GpuResourceManager& resources)
		: resources(resources)
	{
	}

	UniqueTexture allocateTexture(const char* name);
	bool ensureBilateralHistory();

	GpuResourceManager& resources;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t ray_capacity = 0;
	IBuffer* local_rays = nullptr;
	IBuffer* local_hits = nullptr;
	IBuffer* shadow_rays = nullptr;
	IBuffer* shadow_hits = nullptr;
	IBuffer* sun_shadow_hits = nullptr;
	IBuffer* sun_csm_results = nullptr;
	IBuffer* cached_hit_lighting = nullptr;
	IBuffer* brdf_samples = nullptr;
	IBuffer* brdf_sky_sources = nullptr;
	IBuffer* radiance = nullptr;
	IBuffer* sky_irradiance = nullptr;
	IBuffer* specular_weights = nullptr;
	IBuffer* bounce_rays = nullptr;
	IBuffer* alternate_bounce_rays = nullptr;
	IBuffer* bounce_hits = nullptr;
	IBuffer* bounce_paths = nullptr;
	// NRD owns its own history. Only the bilateral fallback needs a previous surface and radiance pair.
	TracingCacheLifetime lifetime;
	TracingCacheLifetime bilateral_lifetime;
	UniqueTexture light[2];
	UniqueTexture surface[2];
};


// Shared by the scheduled batches, denoiser and resolve. Only the owner retains history.
struct RayTracedGi::Execution
{
	RayTracedGi& owner;
	Buffers& buffers;
	TraceFrame config;
	const scene::Camera& camera;
	const SoftwareGiReceivers& receivers;
	RayTracedGiGeometry geometry;
	SoftwareGiLights lights;
	const SoftwareGiSky& sky;
	const RenderPassSettings& settings;
	SharedPrimaryRays primary;
	uint64_t previous_fence;
	SkyBounceCache& sky_cache;
	HitLightingCache* hit_cache;
	const MeshDecalBindings* decals;

	const bool trace_bounces = config.bounce_count > 1 || config.merge_sky_bounces;
	const bool separate_sky = sky.active() && !config.merge_sky_bounces;
	const float sky_intensity = sky.active() ? sky.intensity : 0.0f;
	const bool use_ssr_fallback = owner.specular_ && receivers.ssr_hits;
	const DirectionalShadowPass* csm = nullptr;
	const IBuffer* receiver_coverage = nullptr;
	uint32_t csm_depth_coverage = 0;
	bool cache_ready = false;
	bool use_sky_cache = false;

	SharedPrimaryRays active_primary{};
	AdaptiveRaySampling* frame_adaptive = primary.adaptive_samples;
	uint32_t sample_offset = 0;
	uint32_t sample_count = 0;
	bool use_hit_cache = false;
	bool share_bounce_paths = false;
	bool use_screen_hits = false;
	uint32_t screen_hit_offset = 0;
	bool defer_screen_lighting = false;

	bool use_history = false;
	uint32_t history_sample_limit = 0;
	float screen_distance = 0.0f;
	bool screen_hierarchy = false;
	bool screen_reprojection = false;
	uint32_t adaptive_block_size = 1;
	uint32_t next = 1 - owner.history_index_;
	const ITexture* filtered = nullptr;

	void prepareSun();
	void prepareFilter();
	void beginCaches(ICommandList& commands);
	bool prepareBatch(ICommandList& commands, uint32_t first_sample, uint32_t shared_samples, uint32_t count);
	void reprojectHits(ICommandList& commands);
	bool shadePrimary(ICommandList& commands, bool accumulate);
	bool traceShadows(ICommandList& commands, IBuffer& rays, IBuffer& hits, IBuffer& shadow_hits, bool trace_sun);
	bool traceBounce(ICommandList& commands, uint32_t bounce);
	bool traceVisibility(ICommandList& commands);
	bool traceSkyAtHit(ICommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t bounce_index, bool terminal = false);
	DescriptorResource raySrv(IBuffer& rays) const;
	DescriptorResource hitSrv(IBuffer& hits) const;
	template<typename Constants>
	bool recordShading(ICommandList& commands, IPipelineState& pipeline, const char* label, IBuffer& output, uint32_t thread_count,
		const Constants& constants, IBuffer& rays, IBuffer& hits, pixelgi::LightingPass lighting = pixelgi::LightingPass::kNone,
		IBuffer* continuation = nullptr);
	bool filter(ICommandList& commands, bool raw);
	bool accumulateHistory(ICommandList& commands);
	bool resolve(ICommandList& commands, ITexture& result);
	bool composite(ICommandList& commands, ITexture& result, ITexture* composite_target);
	void commitHistory();
};

}  // namespace render
