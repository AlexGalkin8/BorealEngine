#include "indirectdiffuse.hpp"
#include "softwaregipass.hpp"
#include "hitlightingcache.hpp"
#include "raytracedgi.hpp"
#include "raytracing/raytracingscene.hpp"
#include "raytracing/raybatch.hpp"

#include "deferredrenderformats.hpp"
#include "rendergraph/rendergraph.hpp"
#include "interface/raytracing.h"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/math/aabb.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>


namespace render {

bool SoftwareGiSky::allowsHitCache(const RenderPassSettings& settings) const
{
	// Full BRDF always merges the sky. Only cosine samples and visibility are shared.
	const auto& diffuse = settings.indirect_diffuse;
	return settings.ray_tracing.hit_lighting_cache && !isolate && (diffuse.usesBrdfBounces() || diffuse.merge_sky_bounces || !active());
}


bool SkyBounceCache::prepare(GpuResourceManager& resources, bool brdf)
{
	const auto allocate = [&](uint32_t stride, EBufferUsage usage, const char* name)
	{
		auto buffer = resources.createUniqueBuffer({ size_t{kCapacity} * stride, 0, stride, usage | EBufferUsage::kUnorderedAccess },
			EGpuMemoryGroup::kRayTracing);
		if (buffer)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
		}
		return buffer;
	};
	if (!owners_)
	{
		owners_ = allocate(sizeof(uint32_t), EBufferUsage::kTypedUint32, "SkyBounceCacheOwners");
		if (!owners_) return false;
	}
	owners_lifetime_.touch();
	// BRDF continuation looks up the representative in the current batch of hits.
	if (brdf) return true;
	if (!keys_)
	{
		auto keys = allocate(5 * sizeof(uint32_t), EBufferUsage::kStructured, "SkyBounceCacheKeys");
		if (!keys) return false;
		auto lighting = allocate(4 * sizeof(float), EBufferUsage::kStructured, "SkyBounceCacheLighting");
		if (!lighting) return false;
		keys_ = std::move(keys);
		lighting_ = std::move(lighting);
	}
	lighting_lifetime_.touch();
	return true;
}


void SkyBounceCache::recordSubmission(DeferredReleaseQueue& releases, FenceValue fence)
{
	finishFrame();
	if (const auto last = lighting_lifetime_.recordSubmission(fence))
	{
		releases.retire(std::move(keys_), last);
		releases.retire(std::move(lighting_), last);
	}
	if (const auto last = owners_lifetime_.recordSubmission(fence)) releases.retire(std::move(owners_), last);
}


bool SkyBounceCache::beginBatch(ICommandList& commands, const ITexture& environment, bool terminal)
{
	if (environment_ != &environment || terminal_ != terminal)
	{
		// A different environment or sample count requires a fresh set of representatives.
		batch_ = 0;
		environment_ = &environment;
		terminal_ = terminal;
	}
	if (batch_ == 0)
	{
		const bool cleared = commands.clearBufferUavUint(*owners_, 0);
		if (!cleared)
		{
			return false;
		}
	}
	++batch_;
	return true;
}


std::unique_ptr<SoftwareGiPass> SoftwareGiPass::create(IRenderDevice& device, IPipelineStateManager& pipeline_states,
	const ITexture& white_texture, RayTracingScene& ray_scene)
{
	GraphicsPipelineDesc resolve{};
	resolve.output_merger_state.addRenderTarget(kSceneLightingFormat);
	resolve.output_merger_state.depth_stencil.depth_enable = false;
	resolve.output_merger_state.depth_stencil.depth_write = false;
	resolve.shader_state.shader_name = "lighting/diffuse/ssgi_composite";
	resolve.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	resolve.output_merger_state.render_targets[0].blend = EBlendMode::kAdditiveRgb;
	IPipelineState* composite = pipeline_states.createPipelineState(resolve);
	if (!composite)
	{
		return nullptr;
	}
	return std::unique_ptr<SoftwareGiPass>(
		new SoftwareGiPass(device, white_texture, ray_scene, *composite));
}


SoftwareGiLights SoftwareGiPass::makeLights(const scene::PointLight* point, const scene::DirectionalLight& sun, bool sun_shadows)
{
	SoftwareGiLights lights;
	if (point)
	{
		lights.point_position = point->position;
		lights.point_radius = point->radius;
		lights.point_gain = math::Vector3::max(point->color, math::Vector3{}) * point->intensity;
		lights.point_shadows = point->casts_shadows ? 1u : 0u;
	}
	const float direction_length_sq = sun.direction_to_light.lengthSq();
	if (sun.enabled && sun.intensity > 0.0f && std::isfinite(sun.intensity) &&
		direction_length_sq > 0.0f && std::isfinite(direction_length_sq))
	{
		lights.sun_direction = sun.direction_to_light.normalize();
		lights.sun_gain = math::Vector3::max(sun.color, math::Vector3{}) * sun.intensity;
		lights.sun_shadows = sun_shadows ? 1u : 0u;
	}
	return lights;
}


bool SoftwareGiPass::prepareScene(std::span<const StaticMeshDraw> draws, uint64_t geometry_version, uint64_t mesh_snapshot,
	ERayTracingGeometryLod lod)
{
	const uint64_t previous_version = ray_scene_.geometry().history_version;
	if (!ray_scene_.prepare(draws, geometry_version, lod, &white_texture_, mesh_snapshot))
	{
		return false;
	}
	if (previous_version != ray_scene_.geometry().history_version)
	{
		invalidateHistory();
	}
	return true;
}


bool SoftwareGiPass::prepareDiffuse(const GiGraph& gi)
{
	PROFILE_CPU("Software GI");
	const auto& mesh = ray_scene_.geometry();
	const auto extent = mesh.bounds.size();
	if (mesh.vertex_count < 6 || extent.x <= 0.01f || extent.y <= 0.01f || extent.z <= 0.01f)
	{
		return false;
	}
	return prepareTrace(diffuse_, gi);
}


bool SoftwareGiPass::addTrace(GiGraph& gi, bool specular, const DiffusePrimaryBatches* batches)
{
	auto& path = specular ? specular_ : diffuse_;
	if (!prepareTrace(path, gi)) return true;
	return path.trace->addPasses(gi, *this, batches);
}


#ifndef BOREAL_DEPLOY
void SoftwareGiPass::retryFailedPipelines()
{
	for (auto* path : { &diffuse_, &specular_ })
	{
		if (!path->trace || path->trace->needsPipelineRetry()) path->initialized = false;
	}
}
#endif


bool SoftwareGiPass::prepareTrace(TracePath& path, const GiGraph& gi)
{
	const bool mesh_decals = gi.targets.mesh_decals != nullptr;
	if (!path.initialized || path.mesh_decals != mesh_decals)
	{
		auto next = RayTracedGi::create(device_, ray_scene_.tracer(), composite_pipeline_, path.specular, mesh_decals);
		// Keep a working fallback on retry, but never reuse it with a different material layout.
		if (next || path.mesh_decals != mesh_decals)
		{
			if (path.trace) device_.getResourceManager().deferredReleases().retire(std::move(path.trace), last_use_);
			path.trace = std::move(next);
		}
		path.mesh_decals = mesh_decals;
		path.initialized = true;
	}
	return path.trace != nullptr;
}


RayTracedGiGeometry SoftwareGiPass::getTraceGeometry() const
{
	const auto& mesh = ray_scene_.geometry();
	return {
		*mesh.bvh, *mesh.vertices, *mesh.triangles, *mesh.materials, *mesh.surface_vertices,
		mesh.textures, mesh.trace_distance, mesh.version, mesh.history_version, mesh.bounds
	};
}


bool SoftwareGiPass::addPairedPrimary(GiGraph& gi)
{
	if (!prepareTrace(diffuse_, gi) || !prepareTrace(specular_, gi)) return true;
	auto& graph = gi.targets.graph;
	const auto& settings = gi.frame.passes;
	const bool share_with_sky = gi.requested.share_primary_rays;
	const auto& size = graph.getTexture(gi.targets.depth)->desc;
	const uint32_t width = size.width;
	const uint32_t height = size.height;
	const auto [diffuse_width, diffuse_height] = getSoftwareGiPixelTraceSize(width, height, settings.indirect_diffuse.resolution);
	const auto [specular_width, specular_height] = getSoftwareGiPixelTraceSize(width, height, settings.indirect_specular.resolution);
	const uint32_t shared_samples = share_with_sky ?
		std::clamp(settings.indirect_diffuse.rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel) : 1u;
	const uint32_t pixels = diffuse_width * diffuse_height;
	const uint32_t diffuse_count = pixels * raySamplesPerBatch(pixels, shared_samples);
	const uint32_t specular_count = specular_width * specular_height;
	if (!diffuse_count || !specular_count) return false;
	const size_t count = size_t(diffuse_count) + specular_count;
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	const auto rays = graph.createBuffer("PairedPrimaryRays", { count * kRayStride, 0, kRayStride, usage }, EGpuMemoryGroup::kRayTracing);
	const auto hits = graph.createBuffer("PairedPrimaryHits", { count * kRayHitStride, 0, kRayHitStride, usage }, EGpuMemoryGroup::kRayTracing);
	const PrimaryScratch specular_scratch(graph, specular_count, specular_count,
		getAdaptiveRayBlockSize(settings.indirect_specular.resolution) > 1, false, true);
	const PrimaryScratch diffuse_scratch(graph, diffuse_count, diffuse_count,
		!share_with_sky && getAdaptiveRayBlockSize(settings.indirect_diffuse.resolution) > 1,
		!share_with_sky && gi.requested.hybrid_diffuse, false);
	gi.rays = rays;
	gi.hits = hits;
	gi.specular_scratch = specular_scratch;
	gi.specular_buffers = { rays, hits };
	specular_scratch.appendTo(gi.specular_buffers);
	if (!share_with_sky || !gi.requested.trace_sky_irradiance)
	{
		gi.diffuse_scratch = diffuse_scratch;
		gi.diffuse_buffers = { rays, hits };
		diffuse_scratch.appendTo(gi.diffuse_buffers);
	}
	return graph.addPass("Indirect Diffuse + Specular/Paired Primary", [&](RenderGraphBuilder& builder)
	{
		builder.when([&gi] { return gi.paths.pair_primary_rays; });
		gi.readReceivers(builder);
		builder.write(rays);
		builder.write(hits);
		specular_scratch.write(builder);
		diffuse_scratch.write(builder);
	}, [=, this, &gi, &settings](RenderGraphContext& context)
	{
		used_this_frame_ = true;
		const auto& camera = gi.frame.camera;
		const auto& receivers = *gi.receivers;
		const auto& diffuse_sky = gi.frame.sky;
		const auto& specular_sky = gi.frame.environment;
		const auto geometry = getTraceGeometry();
		auto lights = gi.frame.lights;
		lights.sun_trace_distance = geometry.distance;
		PairedPrimaryRays batch{};
		auto& commands = context.commands;
		auto& primary_rays = context.getBuffer(rays);
		auto& primary_hits = context.getBuffer(hits);
		SET_RENDER_OBJECT_DEBUG_NAME(primary_rays, "PairedPrimaryRays");
		SET_RENDER_OBJECT_DEBUG_NAME(primary_hits, "PairedPrimaryHits");
		batch.diffuse = { &primary_rays, &primary_hits, 0, diffuse_count, share_with_sky };
		batch.specular = { &primary_rays, &primary_hits, diffuse_count, specular_count };
		const bool specular_ready = specular_.trace->preparePrimary(context, specular_scratch, camera, receivers, geometry, lights, specular_sky,
			settings, batch.specular, last_use_);
		bool success = specular_ready;
		if (success && !share_with_sky)
		{
			const SoftwareGiLights diffuse_lights = diffuse_sky.isolate ? SoftwareGiLights{} : lights;
			success = diffuse_.trace->preparePrimary(context, diffuse_scratch, camera, receivers, geometry, diffuse_lights, diffuse_sky,
				settings, batch.diffuse, last_use_);
			if (success)
			{
				PROFILE_GPU(commands, "Trace paired closest hits");
				success = traceRayBatch(ray_scene_.tracer(), commands, geometry.bvh, primary_rays, primary_hits, batch.rayCount(),
					true, ERayTraceStage::kGiPrimary, specular_count);
#ifndef BOREAL_DEPLOY
				gi.frame.primary_pair_recorded = success;
#endif
			}
		}
		if (success) gi.frame.paired = batch;
	});
}


bool SoftwareGiPass::addPairedShadows(GiGraph& gi)
{
	if (!gi.rays) return true;
	auto& graph = gi.targets.graph;
	const auto& settings = gi.frame.passes;
	auto lights = gi.frame.lights;
	auto& plan = gi.frame.shadow_pairing;
	plan = {
		.sky_only = gi.frame.sky.isolate,
		.reproject = settings.indirect_diffuse.reproject_hits && gi.requested.hybrid_diffuse,
		.hit_cache = gi.frame.environment == gi.frame.sky && gi.frame.sky.allowsHitCache(settings),
		.sun_shadows = lights.sun_shadows != 0,
		.point_shadows = lights.point_shadows != 0,
		.sun_csm = settings.ray_tracing.sun_csm
	};
	if (!plan.pairSun() && !plan.pairPoint()) return true;
	const auto& size = graph.getTexture(gi.targets.depth)->desc;
	const auto [width, height] = getSoftwareGiPixelTraceSize(size.width, size.height, settings.indirect_diffuse.resolution);
	const auto [sw, sh] = getSoftwareGiPixelTraceSize(size.width, size.height, settings.indirect_specular.resolution);
	const uint32_t pixels = width * height;
	if (!pixels) return false;
	const auto samples = gi.requested.share_primary_rays ?
		std::clamp(settings.indirect_diffuse.rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel) : 1u;
	const uint32_t diffuse_count = pixels * raySamplesPerBatch(pixels, samples);
	const uint32_t specular_count = sw * sh;
	if (!diffuse_count || !specular_count) return false;
	const uint32_t total = diffuse_count + specular_count;
	const auto pair = [&](
		bool sun, ERayTraceStage diffuse_stage, ERayTraceStage specular_stage, const char* ray_name, const char* hit_name,
		[[maybe_unused]] const char* label)
	{
		constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		const auto rays = graph.createBuffer(ray_name, { size_t(total) * kRayStride, 0, kRayStride, usage }, EGpuMemoryGroup::kRayTracing);
		const auto hits = graph.createBuffer(hit_name, { size_t(total) * kRayAnyHitStride, 0, kRayAnyHitStride, usage }, EGpuMemoryGroup::kRayTracing);
		gi.specular_buffers.push_back(hits);
		gi.diffuse_buffers.push_back(hits);
		return graph.addPass(label, [&](RenderGraphBuilder& builder)
		{
			builder.when([&gi] { return bool(gi.frame.paired); });
			builder.read(gi.ready);
			builder.read(*gi.rays);
			builder.read(*gi.hits);
			builder.write(rays);
			builder.write(hits);
		}, [=, this, &gi](RenderGraphContext& context) mutable
		{
			auto& diffuse = gi.primary();
			auto& specular = gi.frame.paired.specular;
			if (!diffuse || !specular || (gi.requested.share_primary_rays && !gi.frame.sky_result.primary)) return;
			const auto geometry = getTraceGeometry();
			lights.sun_trace_distance = geometry.distance;
			auto& diffuse_output = sun ? diffuse.sun : diffuse.point;
			auto& specular_output = sun ? specular.sun : specular.point;
			auto& commands = context.commands;
			auto& shadow_rays = context.getBuffer(rays);
			auto& shadow_hits = context.getBuffer(hits);
			SET_RENDER_OBJECT_DEBUG_NAME(shadow_rays, ray_name);
			SET_RENDER_OBJECT_DEBUG_NAME(shadow_hits, hit_name);
			const SharedRayRange a{ &shadow_rays, &shadow_hits, 0, diffuse_count };
			const SharedRayRange b{ &shadow_rays, &shadow_hits, diffuse_count, specular_count };
			const auto generate = [&](RayTracedGi& trace, const SharedPrimaryRays& primary, const SharedRayRange& output)
			{
				const SharedRayRange input{ primary.rays, primary.hits, primary.first_ray, output.ray_count };
				return trace.generateShadowRays(commands, geometry, lights, input, output, sun);
			};
			if (!generate(*diffuse_.trace, diffuse, a) || !generate(*specular_.trace, specular, b))
			{
				return;
			}
			PROFILE_GPU(commands, label);
			const bool traced = traceRayBatch(ray_scene_.tracer(), commands, geometry.bvh, shadow_rays, shadow_hits, total,
				false, diffuse_stage, specular_count, specular_stage);
			if (traced)
			{
				diffuse_output = a;
				specular_output = b;
			}
		});
	};
	if (plan.pairSun() && !pair(true, ERayTraceStage::kGiSun, ERayTraceStage::kSpecularSun,
		"PairedSunRays", "PairedSunHits", "Trace paired sun shadows")) return false;
	return !plan.pairPoint() || pair(false, ERayTraceStage::kGiPoint, ERayTraceStage::kSpecularPoint,
		"PairedPointRays", "PairedPointHits", "Trace paired point shadows");
}


HitLightingCache* SoftwareGiPass::prepareHitCache(bool specular, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
	bool shared, bool local, uint64_t version)
{
	if (!specular)
	{
		hit_lighting_cache_ready_ = false;
		return hit_lighting_cache_.prepare(device_, shared, local) ? &hit_lighting_cache_ : nullptr;
	}
	return shared && hit_lighting_cache_ready_ && lights == cached_hit_lights_ && sky == cached_hit_sky_ &&
		version == cached_hit_geometry_version_ ? &hit_lighting_cache_ : nullptr;
}


void SoftwareGiPass::invalidateHistory()
{
	invalidatePixelHistory();
	invalidateSpecularHistory();
}


void SoftwareGiPass::invalidatePixelHistory()
{
	diffuse_.invalidateHistory();
}


void SoftwareGiPass::invalidateSpecularHistory()
{
	specular_.invalidateHistory();
}


bool SoftwareGiPass::usedScreenTrace() const
{
	return diffuse_.trace && diffuse_.trace->usedScreenTrace();
}


void SoftwareGiPass::recordSubmission(uint64_t fence)
{
	if (diffuse_.trace) diffuse_.trace->recordSubmission(fence);
	if (specular_.trace) specular_.trace->recordSubmission(fence);
	hit_lighting_cache_ready_ = false;
	auto& releases = device_.getResourceManager().deferredReleases();
	sky_bounce_cache_.recordSubmission(releases, fence);
	hit_lighting_cache_.recordSubmission(releases, fence);
	if (fence != 0)
	{
		if (used_this_frame_)
		{
			last_use_ = fence;
			used_this_frame_ = false;
		}
	}
}


SoftwareGiPass::TracePath::TracePath(bool specular)
	: specular(specular)
{}


SoftwareGiPass::TracePath::~TracePath() = default;


void SoftwareGiPass::TracePath::invalidateHistory()
{
	if (trace)
	{
		trace->invalidateHistory();
	}
}


SoftwareGiPass::~SoftwareGiPass()
{
	if (last_use_)
	{
		device_.waitForDirectQueue(last_use_);
	}
}


SoftwareGiPass::SoftwareGiPass(IRenderDevice& device, const ITexture& white_texture, RayTracingScene& ray_scene,
	IPipelineState& composite)
	: device_(device)
	, white_texture_(white_texture)
	, ray_scene_(ray_scene)
	, diffuse_(false)
	, specular_(true)
	, composite_pipeline_(composite)
{
}

}  // namespace render
