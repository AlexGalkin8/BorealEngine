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

namespace {

bool canCacheHitLighting(const RenderPassSettings& settings, const SoftwareGiSky& sky)
{
	// Full BRDF always merges the sky. Only cosine samples and visibility are shared.
	const auto& diffuse = settings.indirect_diffuse;
	return settings.ray_tracing.hit_lighting_cache && !sky.isolate && (diffuse.usesBrdfBounces() || diffuse.merge_sky_bounces || !sky.active());
}

}  // namespace


std::unique_ptr<SkyBounceCache> SkyBounceCache::create(GpuResourceManager& resources)
{
	auto cache = std::unique_ptr<SkyBounceCache>(new SkyBounceCache());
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
	cache->owners_ = allocate(sizeof(uint32_t), EBufferUsage::kTypedUint32, "SkyBounceCacheOwners");
	cache->keys_ = allocate(5 * sizeof(uint32_t), EBufferUsage::kStructured, "SkyBounceCacheKeys");
	cache->lighting_ = allocate(4 * sizeof(float), EBufferUsage::kStructured, "SkyBounceCacheLighting");
	return cache->owners_ && cache->keys_ && cache->lighting_ ? std::move(cache) : nullptr;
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


bool SoftwareGiPass::addTrace(GiGraph& gi, bool specular)
{
	auto& path = specular ? specular_ : diffuse_;
	if (!prepareTrace(path, gi)) return true;
	return path.trace->addPasses(gi, *this);
}


bool SoftwareGiPass::prepareTrace(TracePath& path, const GiGraph& gi)
{
	const bool mesh_decals = gi.targets.mesh_decals != nullptr;
	if (!path.initialized || path.mesh_decals != mesh_decals)
	{
		// Scene changes may switch material permutations while the previous history is still in flight.
		if (path.trace) device_.getResourceManager().deferredReleases().retire(std::move(path.trace), last_use_);
		path.trace = RayTracedGi::create(device_, ray_scene_.tracer(), composite_pipeline_, path.specular, mesh_decals);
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


SkyBounceCache* SoftwareGiPass::getSkyBounceCache(const SoftwareGiSky& sky, const RenderPassSettings& settings)
{
	if (!settings.ray_tracing.sky_bounce_cache || !sky.active())
	{
		return nullptr;
	}
	if (!sky_bounce_cache_)
	{
		sky_bounce_cache_ = SkyBounceCache::create(device_.getResourceManager());
	}
	return sky_bounce_cache_.get();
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
	const uint32_t diffuse_count = diffuse_width * diffuse_height * shared_samples;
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
			settings, batch.specular, last_use_, getSkyBounceCache(specular_sky, settings));
		bool success = specular_ready;
		if (success && !share_with_sky)
		{
			const SoftwareGiLights diffuse_lights = diffuse_sky.isolate ? SoftwareGiLights{} : lights;
			success = diffuse_.trace->preparePrimary(context, diffuse_scratch, camera, receivers, geometry, diffuse_lights, diffuse_sky,
				settings, batch.diffuse, last_use_, getSkyBounceCache(diffuse_sky, settings));
			if (success)
			{
				PROFILE_GPU(commands, "Trace paired closest hits");
				success = traceRayBatch(ray_scene_.tracer(), commands, geometry.bvh, primary_rays, primary_hits, batch.rayCount(),
					true, ERayTraceStage::kGiPrimary, specular_count);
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
	const bool reproject = settings.indirect_diffuse.reproject_hits && gi.requested.hybrid_diffuse;
	const bool cache = gi.frame.environment == gi.frame.sky && canCacheHitLighting(settings, gi.frame.sky);
	const bool pair_sun = lights.sun_shadows && !settings.ray_tracing.sun_csm;
	if (gi.frame.sky.isolate || reproject || cache || (!lights.point_shadows && !pair_sun)) return true;
	const auto& size = graph.getTexture(gi.targets.depth)->desc;
	const auto [width, height] = getSoftwareGiPixelTraceSize(size.width, size.height, settings.indirect_diffuse.resolution);
	const auto [sw, sh] = getSoftwareGiPixelTraceSize(size.width, size.height, settings.indirect_specular.resolution);
	const uint32_t pixels = width * height;
	if (!pixels) return false;
	const auto samples = gi.requested.share_primary_rays ?
		std::clamp(settings.indirect_diffuse.rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel) : 1u;
	const uint32_t diffuse_count = pixels * std::min(samples, kRayBatchSize / pixels);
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
	if (pair_sun && !pair(true, ERayTraceStage::kGiSun, ERayTraceStage::kSpecularSun,
		"PairedSunRays", "PairedSunHits", "Trace paired sun shadows")) return false;
	return !lights.point_shadows || pair(false, ERayTraceStage::kGiPoint, ERayTraceStage::kSpecularPoint,
		"PairedPointRays", "PairedPointHits", "Trace paired point shadows");
}


HitLightingCache* SoftwareGiPass::prepareHitCache(bool specular, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
	const RenderPassSettings& settings, uint64_t version)
{
	const bool diffuse = !specular;
	HitLightingCache* hit_cache = nullptr;
	if (diffuse)
	{
		hit_lighting_cache_ready_ = false;
		const bool share_diffuse = settings.indirect_diffuse.usesBrdfBounces() && settings.indirect_diffuse.rays_per_pixel == 1;
		if ((settings.indirect_specular.software_specular || share_diffuse) && canCacheHitLighting(settings, sky))
		{
			if (!hit_lighting_cache_)
			{
				hit_lighting_cache_ = HitLightingCache::create(device_);
			}
			hit_cache = hit_lighting_cache_.get();
		}
	}
	else if (canCacheHitLighting(settings, sky) && hit_lighting_cache_ready_ && lights == cached_hit_lights_ &&
		sky == cached_hit_sky_ && version == cached_hit_geometry_version_)
	{
		hit_cache = hit_lighting_cache_.get();
	}
	return hit_cache;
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
	if (sky_bounce_cache_)
	{
		sky_bounce_cache_->finishFrame();
	}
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
