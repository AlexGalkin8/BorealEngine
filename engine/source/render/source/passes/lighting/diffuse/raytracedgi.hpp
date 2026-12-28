#pragma once

#include "rendergraph/transientresourcepool.hpp"

#include <optional>

#include "softwaregipass.hpp"
#include "passes/lighting/denoising/denoiser.hpp"

#include <engine/math/aabb.h>
#include <engine/math/matrix.h>
#include <engine/render/raytracestats.h>


namespace render {
struct GiGraph;

class AdaptiveRaySampling;
class DiffuseScreenTrace;
class RenderGraphBuilder;
class RenderGraphContext;

// Per-batch outputs shared by primary generation, visibility and reconstruction.
struct PrimaryScratch
{
	std::optional<GraphBufferHandle> representatives;
	std::optional<GraphBufferHandle> screen_hits;
	std::optional<GraphBufferHandle> weights;

	PrimaryScratch(RenderGraph& graph, uint32_t pixels, uint32_t rays, bool adaptive, bool screen, bool specular);
	void write(RenderGraphBuilder& builder) const;
	void read(RenderGraphBuilder& builder) const;
	void appendTo(std::vector<GraphBufferHandle>& buffers) const;
	void bind(RenderGraphContext& context, AdaptiveRaySampling* adaptive, DiffuseScreenTrace* screen,
		uint32_t width, uint32_t height) const;
};

class IRayTracing;
class HitLightingCache;
class IBuffer;
class ICommandList;
struct DescriptorResource;

struct RayTracedGiGeometry
{
	IBuffer& bvh;
	IBuffer& vertices;
	IBuffer& triangles;
	IBuffer& materials;
	IBuffer& surface_vertices;
	std::span<const DescriptorResource> textures;
	float distance;
	uint64_t version;
	uint64_t history_version;
	math::AABB bounds;
};


class RayTracedGi final
{
public:
	static std::unique_ptr<RayTracedGi> create(IRenderDevice& device, IRayTracing& tracer, IPipelineState& composite,
		bool specular, bool mesh_decals);

	bool addPasses(GiGraph& gi, SoftwareGiPass& software);
	bool preparePrimary(RenderGraphContext& context, const PrimaryScratch& scratch, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
		const RayTracedGiGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
		const RenderPassSettings& settings, SharedPrimaryRays& output, uint64_t previous_fence, SkyBounceCache* sky_cache);
	bool generateShadowRays(ICommandList& commands, const RayTracedGiGeometry& geometry, const SoftwareGiLights& lights,
		const SharedRayRange& input, const SharedRayRange& output, bool sun);
	void invalidateHistory();
	void recordSubmission(FenceValue fence);
	bool usedScreenTrace() const { return used_screen_trace_; }
	bool usedHitCache() const { return used_hit_cache_; }

	~RayTracedGi();

private:
	struct Buffers;
	struct Execution;
	struct TraceFrame
	{
		uint32_t pixel_count;
		uint32_t rays_per_pixel;
		uint32_t rays_per_batch;
		uint32_t bounce_count;
		bool use_sky_cache;
		bool merge_sky_bounces;
		bool brdf_bounces;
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
		IPipelineState* generate_bounce;
		IPipelineState* generate_cached_brdf;
		IPipelineState* shade;
		IPipelineState* shade_with_bounces;
	};

	RayTracedGi(IRenderDevice& device, IRayTracing& tracer, IPipelineState& generate, IPipelineState& shadow,
		IPipelineState& shade, IPipelineState& generate_bounce, IPipelineState& generate_brdf_bounce,
		IPipelineState& shade_bounce, IPipelineState& shade_with_bounces,
		IPipelineState& generate_sky,
		IPipelineState& reduce_sky, SkyCachePipelines sky_cache_pipelines, HitCachePipelines hit_cache_pipelines, IPipelineState& history,
		IPipelineState& resolve,
		IPipelineState& composite, IPipelineState* csm_shadow, IPipelineState* csm_merge, bool specular);

	bool resize(uint32_t width, uint32_t height, uint32_t ray_capacity, uint64_t previous_fence);
	TraceFrame layout(uint32_t pixels, const SoftwareGiLights& lights, const SoftwareGiSky& sky, const RenderPassSettings& settings) const;
	TraceFrame prepareFrame(const SoftwareGiReceivers& receivers, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
		const RenderPassSettings& settings, const SharedPrimaryRays& primary, uint64_t previous_fence, SkyBounceCache* sky_cache);
	bool generatePrimary(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
		const RenderPassSettings& settings, SharedPrimaryRays& output, float distance, uint32_t sample_offset, uint32_t sample_count,
		bool allow_adaptive = true);
	void bindScratch(RenderGraphContext& context, const PrimaryScratch& scratch);
	bool trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count, bool closest, ERayTraceStage stage,
		IBuffer* csm_results = nullptr);

private:
	IRenderDevice& device_;
	IRayTracing& tracer_;
	IPipelineState& generate_;
	IPipelineState& shadow_;
	IPipelineState& shade_;
	IPipelineState& generate_bounce_;
	IPipelineState& generate_brdf_bounce_;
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
	Denoiser denoiser_;
	math::Matrix4x4 previous_view_ = math::Matrix4x4::identity();
	math::Matrix4x4 previous_view_projection_ = math::Matrix4x4::identity();
	SoftwareGiLights previous_lights_{};
	SoftwareGiSky previous_sky_{};
	uint64_t geometry_history_version_ = 0;
	uint64_t decal_revision_ = 0;
	uint64_t previous_geometry_version_ = 0;
	uint32_t sample_offset_ = 0;
	uint32_t previous_rays_per_pixel_ = 0;
	uint32_t previous_bounce_count_ = 0;
	uint32_t history_index_ = 0;
	bool history_valid_ = false;
	bool previous_shared_primary_ = false;
	bool previous_sky_cache_ = false;
	uint32_t previous_adaptive_block_size_ = 1;
	bool previous_merge_sky_bounces_ = false;
	bool previous_brdf_bounces_ = false;
	bool previous_sun_csm_ = false;
	bool previous_ssr_fallback_ = false;
	bool previous_ssr_hierarchical_ = false;
	float previous_screen_distance_ = 0.0f;
	bool previous_screen_hierarchy_ = false;
	bool previous_screen_reprojection_ = false;
	bool previous_hit_cache_ = false;
	bool used_hit_cache_ = false;
	bool used_screen_trace_ = false;
};

}  // namespace render
