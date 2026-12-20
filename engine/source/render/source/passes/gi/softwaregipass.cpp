#include "softwaregipass.hpp"
#include "hitlightingcache.hpp"
#include "softwaregipixeltrace.hpp"
#include "radeonraysscene.hpp"
#include "softwarerays.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "interface/d3d12/d3d12radeonrays.hpp"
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
	return settings.software_gi_hit_lighting_cache && settings.software_gi_diffuse_bounces == 1 &&
		!sky.isolate && (settings.software_gi_merge_sky_bounces || !sky.active());
}

}  // namespace


std::unique_ptr<SkyBounceCache> SkyBounceCache::create(GpuResourceManager& resources)
{
	auto cache = std::unique_ptr<SkyBounceCache>(new SkyBounceCache(resources));
	const auto allocate = [&](uint32_t stride, EBufferUsage usage, const char* name)
	{
		IBuffer* buffer = resources.createBuffer({ size_t{kCapacity} * stride, 0, stride, usage | EBufferUsage::kUnorderedAccess });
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
	using State = EResourceState;
	if (environment_ != &environment || terminal_ != terminal)
	{
		// A different environment or sample count requires a fresh set of representatives.
		batch_ = 0;
		environment_ = &environment;
		terminal_ = terminal;
	}
	if (batch_ == 0)
	{
		commands.transitionBuffer(*owners_, State::kCommon, State::kUnorderedAccess);
		const bool cleared = commands.clearBufferUavUint(*owners_, 0);
		commands.transitionBuffer(*owners_, State::kUnorderedAccess, State::kCommon);
		if (!cleared)
		{
			return false;
		}
	}
	++batch_;
	return true;
}


SkyBounceCache::~SkyBounceCache()
{
	for (IBuffer* buffer : { owners_, keys_, lighting_ })
	{
		if (buffer)
		{
			resources_.releaseBuffer(*buffer);
		}
	}
}


std::unique_ptr<SoftwareGiPass> SoftwareGiPass::create(IRenderDevice& device, IPipelineStateManager& pipeline_states,
	const ITexture& white_texture, RadeonRaysScene& ray_scene)
{
	GraphicsPipelineDesc resolve{};
	resolve.output_merger_state.addRenderTarget(kSceneLightingFormat);
	resolve.output_merger_state.depth_stencil.depth_enable = false;
	resolve.output_merger_state.depth_stencil.depth_write = false;
	resolve.shader_state.shader_name = "gi/ssgi_composite";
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
	const uint64_t previous_version = ray_scene_.geometry().version;
	if (!ray_scene_.prepare(draws, geometry_version, lod, &white_texture_, mesh_snapshot))
	{
		return false;
	}
	if (previous_version != ray_scene_.geometry().version)
	{
		invalidateHistory();
	}
	return true;
}


bool SoftwareGiPass::prepareDiffuse()
{
	PROFILE_CPU("Software GI");
	const auto& mesh = ray_scene_.geometry();
	const auto extent = mesh.bounds.size();
	if (mesh.vertex_count < 6 || extent.x <= 0.01f || extent.y <= 0.01f || extent.z <= 0.01f)
	{
		return false;
	}
	return prepareTrace(diffuse_);
}


const ITexture* SoftwareGiPass::resolve(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture* composite_target,
	const SoftwareGiLights& pixel_lights, const SoftwareGiSky& sky, const RenderPassSettings& settings,
	const SharedPrimaryRays& primary)
{
	return resolvePixels(diffuse_, camera, receivers, sky.isolate ? SoftwareGiLights{} : pixel_lights,
		sky, settings, primary, composite_target);
}


const ITexture* SoftwareGiPass::resolveSpecular(const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	SoftwareGiLights lights, const SoftwareGiSky& sky, const RenderPassSettings& settings, const SharedPrimaryRays& primary)
{
	PROFILE_CPU("Indirect Specular");
	if (!prepareTrace(specular_))
	{
		return nullptr;
	}
	return resolvePixels(specular_, camera, receivers, lights, sky, settings, primary, nullptr);
}


bool SoftwareGiPass::prepareTrace(TracePath& path)
{
	if (!path.initialized)
	{
		path.trace = SoftwareGiPixelTrace::create(device_, ray_scene_.tracer(), composite_pipeline_, path.specular);
		path.initialized = true;
	}
	return path.trace != nullptr;
}


SoftwareGiTraceGeometry SoftwareGiPass::getTraceGeometry() const
{
	const auto& mesh = ray_scene_.geometry();
	return {
		*mesh.bvh, *mesh.vertices, *mesh.triangles, *mesh.materials, *mesh.surface_vertices, mesh.textures, mesh.trace_distance, mesh.version, mesh.bounds
	};
}


SkyBounceCache* SoftwareGiPass::getSkyBounceCache(const SoftwareGiSky& sky, const RenderPassSettings& settings)
{
	if (!settings.software_gi_sky_bounce_cache || !sky.active())
	{
		return nullptr;
	}
	if (!sky_bounce_cache_)
	{
		sky_bounce_cache_ = SkyBounceCache::create(device_.getResourceManager());
	}
	return sky_bounce_cache_.get();
}


PairedPrimaryRays SoftwareGiPass::preparePairedPrimary(const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	SoftwareGiLights lights, const SoftwareGiSky& diffuse_sky, const SoftwareGiSky& specular_sky,
	const RenderPassSettings& settings, bool share_with_sky)
{
	if (!diffuse_.trace || !prepareTrace(specular_))
	{
		return {};
	}
	const uint32_t width = receivers.depth.getWidth();
	const uint32_t height = receivers.depth.getHeight();
	const auto [diffuse_width, diffuse_height] = getSoftwareGiPixelTraceSize(width, height, settings.software_gi_pixel_resolution);
	const auto [specular_width, specular_height] = getSoftwareGiPixelTraceSize(width, height, settings.software_specular_resolution);
	const uint32_t shared_samples = share_with_sky ?
		std::clamp(settings.software_gi_rays_per_pixel, kSoftwareGiMinRaysPerPixel, kSoftwareGiMaxRaysPerPixel) : 1u;
	const uint32_t diffuse_count = diffuse_width * diffuse_height * shared_samples;
	const uint32_t specular_count = specular_width * specular_height;
	if (diffuse_count == 0 || specular_count == 0 ||
		!SoftwareRayBatch::prepare(primary_buffers_, device_, last_use_, diffuse_count + specular_count, true,
			"PairedPrimaryRays", "PairedPrimaryHits"))
	{
		return {};
	}
	auto& buffers = *primary_buffers_;
	PairedPrimaryRays batch{
		{ buffers.rays, buffers.hits, 0, diffuse_count, share_with_sky },
		{ buffers.rays, buffers.hits, diffuse_count, specular_count }
	};
	const auto geometry = getTraceGeometry();
	lights.sun_trace_distance = geometry.distance;
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Indirect Diffuse + Specular/Paired Primary");
	const bool specular_ready = specular_.trace->preparePrimary(commands, camera, receivers, geometry, lights, specular_sky,
		settings, batch.specular, last_use_, getSkyBounceCache(specular_sky, settings));
	bool success = specular_ready;
	if (success && !share_with_sky)
	{
		const SoftwareGiLights diffuse_lights = diffuse_sky.isolate ? SoftwareGiLights{} : lights;
		success = diffuse_.trace->preparePrimary(commands, camera, receivers, geometry, diffuse_lights, diffuse_sky,
			settings, batch.diffuse, last_use_, getSkyBounceCache(diffuse_sky, settings));
		if (success)
		{
			PROFILE_GPU(commands, "Trace paired closest hits");
			success = traceSoftwareRays(ray_scene_.tracer(), commands, geometry.bvh, *buffers.rays, *buffers.hits, batch.rayCount(),
				true, ERayTraceStage::kGiPrimary, specular_count);
		}
	}
	device_.submitCommandList(commands);
	used_this_frame_ = true;
	return success ? batch : PairedPrimaryRays{};
}


void SoftwareGiPass::preparePairedShadows(const SoftwareGiReceivers& receivers, SoftwareGiLights lights, const SoftwareGiSky& diffuse_sky,
	const SoftwareGiSky& specular_sky, const RenderPassSettings& settings, SharedPrimaryRays& diffuse, SharedPrimaryRays& specular)
{
	const bool reproject = settings.software_gi_reproject_hits && diffuse.screen_hits && receivers.diffuse_screen_source && receivers.geometric_normal;
	const bool cache = specular_sky == diffuse_sky && canCacheHitLighting(settings, diffuse_sky);
	const bool pair_sun = lights.sun_shadows && !settings.software_gi_sun_csm;
	if (!diffuse || !specular || diffuse_sky.isolate || reproject || cache || (!lights.point_shadows && !pair_sun))
	{
		return;
	}
	const auto [width, height] = getSoftwareGiPixelTraceSize(receivers.depth.getWidth(), receivers.depth.getHeight(),
		settings.software_gi_pixel_resolution);
	const uint32_t pixels = width * height;
	if (pixels == 0)
	{
		return;
	}
	const uint32_t diffuse_count = pixels * std::min(diffuse.ray_count / pixels, kSoftwareRayBatchSize / pixels);
	const uint32_t specular_count = specular.ray_count;
	if (diffuse_count == 0 || specular_count == 0)
	{
		return;
	}
	const auto geometry = getTraceGeometry();
	lights.sun_trace_distance = geometry.distance;
	const uint32_t total = diffuse_count + specular_count;
	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Indirect Diffuse + Specular/Paired Shadows");
	const auto pair = [&](std::unique_ptr<SoftwareRayBatch>& storage, SharedRayRange& diffuse_output, SharedRayRange& specular_output,
		bool sun, ERayTraceStage diffuse_stage, ERayTraceStage specular_stage, const char* ray_name, const char* hit_name,
		[[maybe_unused]] const char* label)
	{
		if (!SoftwareRayBatch::prepare(storage, device_, last_use_, total, false, ray_name, hit_name))
		{
			return;
		}
		const SharedRayRange a{ storage->rays, storage->hits, 0, diffuse_count };
		const SharedRayRange b{ storage->rays, storage->hits, diffuse_count, specular_count };
		const auto generate = [&](SoftwareGiPixelTrace& trace, const SharedPrimaryRays& primary, const SharedRayRange& output)
		{
			const SharedRayRange input{ primary.rays, primary.hits, primary.first_ray, output.ray_count };
			return trace.generateShadowRays(commands, geometry, lights, input, output, sun);
		};
		if (!generate(*diffuse_.trace, diffuse, a) || !generate(*specular_.trace, specular, b))
		{
			return;
		}
		PROFILE_GPU(commands, label);
		const bool traced = traceSoftwareRays(ray_scene_.tracer(), commands, geometry.bvh, *storage->rays, *storage->hits, total,
			false, diffuse_stage, specular_count, specular_stage);
		if (traced)
		{
			diffuse_output = a;
			specular_output = b;
		}
	};
	if (pair_sun)
	{
		pair(paired_sun_buffers_, diffuse.sun, specular.sun, true, ERayTraceStage::kGiSun, ERayTraceStage::kSpecularSun,
			"PairedSunRays", "PairedSunHits", "Trace paired sun shadows");
	}
	if (lights.point_shadows)
	{
		pair(paired_point_buffers_, diffuse.point, specular.point, false, ERayTraceStage::kGiPoint, ERayTraceStage::kSpecularPoint,
			"PairedPointRays", "PairedPointHits", "Trace paired point shadows");
	}
	device_.submitCommandList(commands);
	used_this_frame_ = true;
}


const ITexture* SoftwareGiPass::resolvePixels(TracePath& path, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	SoftwareGiLights lights, const SoftwareGiSky& sky, const RenderPassSettings& settings,
	const SharedPrimaryRays& primary, ITexture* composite_target)
{
	const char* name = path.specular ? "SoftwareSpecularRadiance" : "SoftwareGiIndirect";
	if (!path.trace || !ensureOutput(path.output, receivers.depth, name))
	{
		return nullptr;
	}
	auto& trace = *path.trace;
	const auto geometry = getTraceGeometry();
	lights.sun_trace_distance = geometry.distance;
	used_this_frame_ = true;
	SkyBounceCache* sky_cache = getSkyBounceCache(sky, settings);
	const bool diffuse = !path.specular;
	HitLightingCache* hit_cache = nullptr;
	if (diffuse)
	{
		hit_lighting_cache_ready_ = false;
		if (settings.software_specular_reflections && canCacheHitLighting(settings, sky))
		{
			if (!hit_lighting_cache_)
			{
				hit_lighting_cache_ = HitLightingCache::create(device_);
			}
			hit_cache = hit_lighting_cache_.get();
		}
	}
	else if (settings.software_gi_hit_lighting_cache && hit_lighting_cache_ready_ && lights == cached_hit_lights_ &&
		sky == cached_hit_sky_ && geometry.version == cached_hit_geometry_version_)
	{
		hit_cache = hit_lighting_cache_.get();
	}
	const bool success = trace.execute(camera, receivers, *path.output, geometry, lights, sky, settings, primary, composite_target, last_use_,
		sky_cache, hit_cache);
	if (diffuse && success && hit_cache && trace.usedHitCache())
	{
		cached_hit_lights_ = lights;
		cached_hit_sky_ = sky;
		cached_hit_geometry_version_ = geometry.version;
		hit_lighting_cache_ready_ = true;
	}
	return success ? path.output : nullptr;
}


bool SoftwareGiPass::ensureOutput(ITexture*& output, const ITexture& depth, const char* name)
{
	if (output && output->getWidth() == depth.getWidth() && output->getHeight() == depth.getHeight())
	{
		return true;
	}
	if (output && last_use_ != 0)
	{
		device_.waitForDirectQueue(last_use_);
	}
	ITexture::Desc desc{};
	desc.width = depth.getWidth();
	desc.height = depth.getHeight();
	desc.format = kSceneLightingFormat;
	desc.render_target = true;
	FrameTargetResize resize(device_.getResourceManager());
	resize.allocate(output, desc, name);
	return resize.apply();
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


SoftwareGiPass::TracePath::TracePath(GpuResourceManager& resources, bool specular)
	: resources(resources)
	, specular(specular)
{
}


SoftwareGiPass::TracePath::~TracePath()
{
	if (output)
	{
		resources.releaseTexture(*output);
	}
}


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


SoftwareGiPass::SoftwareGiPass(IRenderDevice& device, const ITexture& white_texture, RadeonRaysScene& ray_scene,
	IPipelineState& composite)
	: device_(device)
	, white_texture_(white_texture)
	, ray_scene_(ray_scene)
	, diffuse_(device.getResourceManager(), false)
	, specular_(device.getResourceManager(), true)
	, composite_pipeline_(composite)
{
}

}  // namespace render
