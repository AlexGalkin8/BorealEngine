#pragma once

#include "softwaregipass.hpp"

#include <engine/math/aabb.h>
#include <engine/math/matrix.h>
#include <engine/render/raytracestats.h>


namespace render {

class D3D12RadeonRays;
class AdaptiveRaySampling;
class DiffuseScreenTrace;
class HitLightingCache;
class IBuffer;
class ICommandList;
class NrdDenoiser;
struct DescriptorResource;
enum class ESoftwareGiDenoiser : uint32_t;

struct SoftwareGiTraceGeometry
{
	IBuffer& bvh;
	IBuffer& vertices;
	IBuffer& triangles;
	IBuffer& materials;
	IBuffer& surface_vertices;
	std::span<const DescriptorResource> textures;
	float distance;
	uint64_t version;
	math::AABB bounds;
};


class SoftwareGiPixelTrace final
{
public:
	static std::unique_ptr<SoftwareGiPixelTrace> create(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& composite,
		bool specular = false);

	bool execute(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture& result,
		const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
		const RenderPassSettings& settings, const SharedPrimaryRays& primary, ITexture* composite_target, uint64_t previous_fence,
		SkyBounceCache* sky_cache, HitLightingCache* hit_cache);
	bool preparePrimary(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
		const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
		const RenderPassSettings& settings, SharedPrimaryRays& output, uint64_t previous_fence, SkyBounceCache* sky_cache);
	bool prepareFirstBounce(ICommandList& commands, const SoftwareGiReceivers& receivers, const SoftwareGiTraceGeometry& geometry,
		const SoftwareGiLights& lights, const SoftwareGiSky& sky, const RenderPassSettings& settings, const SharedPrimaryRays& primary,
		const SharedRayRange& output, uint64_t previous_fence, SkyBounceCache* sky_cache);
	bool generateShadowRays(ICommandList& commands, const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights,
		const SharedRayRange& input, const SharedRayRange& output, bool sun);
	void invalidateHistory();
	bool usedScreenTrace() const { return used_screen_trace_; }
	bool usedHitCache() const { return used_hit_cache_; }

	~SoftwareGiPixelTrace();

private:
	struct Buffers;
	struct TraceFrame
	{
		uint32_t pixel_count;
		uint32_t rays_per_pixel;
		uint32_t rays_per_batch;
		uint32_t bounce_count;
		bool use_sky_cache;
		bool merge_sky_bounces;
	};
	struct SkyCachePipelines
	{
		IPipelineState* claim;
		IPipelineState* generate;
		IPipelineState* reduce;
		IPipelineState* reduce_terminal;

		explicit operator bool() const { return claim && generate && reduce && reduce_terminal; }
	};
	struct HitCachePipelines
	{
		IPipelineState* shade;
		IPipelineState* shade_with_bounces;
	};

	SoftwareGiPixelTrace(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& generate, IPipelineState& shadow,
		IPipelineState& shade, IPipelineState& generate_bounce, IPipelineState& shade_bounce, IPipelineState& shade_with_bounces,
		IPipelineState& generate_sky,
		IPipelineState& reduce_sky, SkyCachePipelines sky_cache_pipelines, HitCachePipelines hit_cache_pipelines, IPipelineState& history,
		IPipelineState& resolve,
		IPipelineState& composite, IPipelineState* csm_shadow, IPipelineState* csm_merge, bool specular);

	bool resize(uint32_t width, uint32_t height, uint32_t ray_capacity, uint32_t bounce_segments, bool trace_sky, uint64_t previous_fence);
	TraceFrame prepareFrame(const SoftwareGiReceivers& receivers, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
		const RenderPassSettings& settings, const SharedPrimaryRays& primary, uint64_t previous_fence, SkyBounceCache* sky_cache);
	bool generatePrimary(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
		const RenderPassSettings& settings, SharedPrimaryRays& output, float distance, uint32_t sample_offset, uint32_t sample_count,
		uint64_t previous_fence, bool allow_adaptive = true);
	bool generateBounceRays(ICommandList& commands, const SoftwareGiTraceGeometry& geometry, const SharedRayRange& input,
		const SharedRayRange& output, uint32_t pixel_count, uint32_t sample_offset, uint32_t bounce);
	bool trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count, bool closest, ERayTraceStage stage,
		IBuffer* csm_results = nullptr);

private:
	IRenderDevice& device_;
	D3D12RadeonRays& tracer_;
	IPipelineState& generate_;
	IPipelineState& shadow_;
	IPipelineState& shade_;
	IPipelineState& generate_bounce_;
	IPipelineState& shade_bounce_;
	IPipelineState& shade_with_bounces_;
	IPipelineState& generate_sky_;
	IPipelineState& reduce_sky_;
	SkyCachePipelines sky_cache_pipelines_;
	HitCachePipelines hit_cache_pipelines_;
	IPipelineState& history_;
	IPipelineState& resolve_;
	IPipelineState& composite_;
	IPipelineState* csm_shadow_;
	IPipelineState* csm_merge_;
	const bool specular_;
	std::unique_ptr<Buffers> buffers_;
	std::unique_ptr<AdaptiveRaySampling> adaptive_;
	std::unique_ptr<DiffuseScreenTrace> screen_trace_;
	bool screen_trace_initialized_ = false;
	struct Denoiser
	{
		std::unique_ptr<NrdDenoiser> nrd;
		bool creation_attempted = false;
		bool fallback_reported = false;
	};
	Denoiser nrd_[2];
	math::Matrix4x4 previous_view_ = math::Matrix4x4::identity();
	math::Matrix4x4 previous_view_projection_ = math::Matrix4x4::identity();
	SoftwareGiLights previous_lights_{};
	SoftwareGiSky previous_sky_{};
	uint64_t geometry_version_ = 0;
	uint32_t sample_offset_ = 0;
	uint32_t previous_rays_per_pixel_ = 0;
	uint32_t previous_bounce_count_ = 0;
	uint32_t history_index_ = 0;
	bool history_valid_ = false;
	bool previous_shared_primary_ = false;
	bool previous_sky_cache_ = false;
	uint32_t previous_adaptive_block_size_ = 1;
	bool previous_merge_sky_bounces_ = false;
	bool previous_sun_csm_ = false;
	bool previous_ssr_fallback_ = false;
	bool previous_ssr_hierarchical_ = false;
	float previous_screen_distance_ = 0.0f;
	bool previous_screen_hierarchy_ = false;
	bool previous_screen_reprojection_ = false;
	bool previous_hit_cache_ = false;
	bool used_hit_cache_ = false;
	bool used_screen_trace_ = false;
	ESoftwareGiDenoiser previous_denoiser_{};
};

}  // namespace render
