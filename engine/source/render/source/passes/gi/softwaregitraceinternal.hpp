#pragma once

#include "softwaregipixeltrace.hpp"
#include "softwarerays.hpp"
#include "interface/commandlist.h"
#include "radeonraysscene.hpp"
#include "passes/shadows/directionalshadowpass.hpp"

#include <engine/render/renderer.h>

#include <initializer_list>


namespace render {

namespace pixelgi {

struct FrameConstants
{
	math::Matrix4x4 inverse_view_projection;
	math::Matrix4x4 view_projection;
	math::Matrix4x4 previous_view_projection;
	uint32_t width;
	uint32_t height;
	uint32_t sample_offset;
	uint32_t history_sample_limit;
	float distance;
	uint32_t sample_count;
	math::Vector3 camera_position;
	uint32_t specular_anti_aliasing;
	uint32_t use_ssr_fallback;
};

static_assert(sizeof(FrameConstants) == 59 * sizeof(uint32_t));

struct PixelLightingConstants
{
	SoftwareGiLightingConstants lighting;
	uint32_t pixel_count;
	uint32_t accumulate;
	uint32_t denoiser;
	float view_depth_offset;
	float view_depth_direction[3];
	float sky_intensity;
	uint32_t trace_width;
	uint32_t trace_height;
	uint32_t use_ssr_fallback;
	uint32_t use_screen_hits;
	uint32_t hit_cache_mask;
};

static_assert(sizeof(PixelLightingConstants) == 33 * sizeof(uint32_t));

struct BounceLightingConstants
{
	SoftwareGiLightingConstants lighting;
	float sky_intensity;
	uint32_t merge_sky;
	uint32_t terminal_bounce;
};

static_assert(sizeof(BounceLightingConstants) == 23 * sizeof(uint32_t));

struct BounceRayConstants
{
	uint32_t pixel_count;
	uint32_t ray_count;
	uint32_t sample_offset;
	uint32_t bounce_index;
};

struct SunShadowConstants
{
	math::Vector3 sun_direction;
	uint32_t ray_count;
	float sun_trace_distance;
	uint32_t depth_coverage_mask;
	uint32_t padding[2];
	DirectionalShadowSamplingConstants sampling;
};

static_assert(sizeof(SunShadowConstants) == 55 * sizeof(uint32_t));

struct SkyRayConstants
{
	uint32_t pixel_count;
	uint32_t first_hit;
	uint32_t hit_count;
	uint32_t primary_sample_offset;
	uint32_t sky_sample_count;
	float trace_distance;
	uint32_t bounce_index;
	uint32_t cache_batch;
	uint32_t cache_mask;
	uint32_t terminal_sky;
	uint32_t specular;
	float sky_intensity;
};

static_assert(sizeof(SkyRayConstants) == 12 * sizeof(uint32_t));

inline constexpr uint32_t kSkySamplesPerHit = 4;

struct ResolveConstants
{
	float near_plane;
	float far_plane;
	uint32_t reblur;
};

using State = EResourceState;

enum class LightingPass
{
	kNone,
	kGenerateBounce,
	kPrimary,
	kPrimaryWithBounces,
	kBounce,
};

inline void transition(ICommandList& commands, std::initializer_list<IBuffer*> buffers, State from, State to)
{
	for (IBuffer* buffer : buffers)
	{
		commands.transitionBuffer(*buffer, from, to);
	}
}

}  // namespace pixelgi


struct SoftwareGiPixelTrace::Buffers
{
	explicit Buffers(GpuResourceManager& resources)
		: resources(resources)
		, storage(resources)
	{
	}

	IBuffer* allocateRayBuffer(uint32_t stride, const char* name)
	{
		return storage.allocate(ray_capacity, stride, name);
	}

	ITexture* allocateTexture(const char* name);
	~Buffers();

	GpuResourceManager& resources;
	SoftwareRayBuffers storage;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t ray_capacity = 0;
	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;
	IBuffer* shadow_rays = nullptr;
	IBuffer* shadow_hits = nullptr;
	IBuffer* sun_shadow_hits = nullptr;
	IBuffer* sun_csm_results = nullptr;
	IBuffer* cached_hit_lighting = nullptr;
	IBuffer* radiance = nullptr;
	IBuffer* sky_irradiance = nullptr;
	IBuffer* specular_weights = nullptr;
	IBuffer* bounce_rays[2]{};
	IBuffer* bounce_hits[2]{};
	IBuffer* bounce_paths = nullptr;
	ITexture* light[2]{};
	ITexture* surface[2]{};
};


// One execution borrows the pass resources for a single command list. Only the owner retains history.
struct SoftwareGiPixelTrace::Execution
{
	SoftwareGiPixelTrace& owner;
	Buffers& buffers;
	const TraceFrame& config;
	const scene::Camera& camera;
	const SoftwareGiReceivers& receivers;
	const SoftwareGiTraceGeometry& geometry;
	const SoftwareGiLights& lights;
	const SoftwareGiSky& sky;
	const RenderPassSettings& settings;
	const SharedPrimaryRays& primary;
	uint64_t previous_fence;
	SkyBounceCache* sky_cache;
	HitLightingCache* hit_cache;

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
	bool use_screen_hits = false;

	using Method = ESoftwareGiDenoiser;
	const Method denoiser = owner.specular_ ? Method::kReblur : settings.software_gi_pixel_denoiser;
	Denoiser& selected = owner.nrd_[denoiser == Method::kRelax ? 1 : 0];
	const bool nrd_requested = denoiser == Method::kReblur || denoiser == Method::kRelax;
	bool try_nrd = false;
	bool use_history = false;
	bool point_light_changed = false;
	uint32_t history_sample_limit = 0;
	float screen_distance = 0.0f;
	bool screen_hierarchy = false;
	bool screen_reprojection = false;
	uint32_t adaptive_block_size = 1;
	const uint32_t next = 1 - owner.history_index_;
	const ITexture* filtered = nullptr;

	void prepareSun();
	void prepareFilter();
	void beginCaches(ICommandList& commands);
	bool traceBatches(ICommandList& commands);
	bool prepareBatch(ICommandList& commands, uint32_t first_sample, uint32_t shared_samples);
	void reprojectHits(ICommandList& commands);
	bool shadePrimary(ICommandList& commands, bool accumulate);
	bool traceShadows(ICommandList& commands, IBuffer& rays, IBuffer& hits, IBuffer& shadow_hits, bool trace_sun);
	bool traceSecondaryBounces(ICommandList& commands, IBuffer& rays, IBuffer& hits);
	bool traceSkyAtHit(ICommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t bounce_index, bool terminal = false);
	DescriptorResource raySrv(IBuffer& rays) const;
	DescriptorResource hitSrv(IBuffer& hits) const;
	template<typename Constants>
	bool recordShading(ICommandList& commands, IPipelineState& pipeline, const char* label, IBuffer& output, uint32_t thread_count,
		const Constants& constants, IBuffer& rays, IBuffer& hits, pixelgi::LightingPass lighting = pixelgi::LightingPass::kNone);
	bool filter(ICommandList& commands);
	bool accumulateHistory(ICommandList& commands);
	bool resolve(ICommandList& commands, ITexture& result, ITexture* composite_target);
	void commitHistory();
};

}  // namespace render
