#include "indirectdiffuse.hpp"

#include "screenspaceglobalilluminationpass.hpp"
#include "passes/lighting/pointlightorder.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>

#include <algorithm>
#include <utility>


namespace render {

void IndirectDiffuseFrame::setLights(const scene::Scene& scene, const ITexture* radiance)
{
	const float intensity = scene.getDiffuseIblIntensity();
	sky = { (passes.indirect_diffuse.sky_bounce || plan.show_gi_sky) ? radiance : nullptr, intensity, plan.show_gi_sky };
	environment = { radiance, intensity };
	if (plan.wants_software_gi || plan.wants_software_specular)
	{
		const auto& points = scene.getPointLights();
		const auto light = std::ranges::find_if(points, isPointLightActive);
		lights = SoftwareGiPass::makeLights(light != points.end() ? &*light : nullptr, scene.getDirectionalLight(), passes.shadows.directional);
	}
}


bool IndirectDiffuseFrame::needsDiffuse() const
{
	return plan.wants_software_gi && (lights.active() || sky.active() || plan.show_gi_sky);
}


bool IndirectDiffuseFrame::needsSoftwareScene() const
{
	return needsDiffuse() || plan.wants_software_specular;
}


std::unique_ptr<IndirectDiffuse> IndirectDiffuse::create(IRenderDevice& device, IPipelineStateManager& pipelines)
{
	auto screen = ScreenSpaceGlobalIlluminationPass::create(device, pipelines);
	if (!screen)
	{
		return nullptr;
	}
	return std::unique_ptr<IndirectDiffuse>(new IndirectDiffuse(device, pipelines, std::move(screen)));
}


IndirectDiffuse::IndirectDiffuse(IRenderDevice& device, IPipelineStateManager& pipelines, std::unique_ptr<IGlobalIlluminationPass> screen)
	: device_(device)
	, pipelines_(pipelines)
	, screen_(std::move(screen))
{}


IndirectDiffuse::~IndirectDiffuse() = default;


LightingPaths IndirectDiffuse::prepare(IndirectDiffuseFrame& frame, RayTracingScene* scene, const ITexture& white, const ITexture& lighting)
{
	bool scene_ready = false;
	if (frame.needsSoftwareScene() && scene)
	{
		if (!software_initialized_)
		{
			software_ = SoftwareGiPass::create(device_, pipelines_, white, *scene);
			software_initialized_ = true;
		}
		scene_ready = software_ && software_->prepareScene(frame.draws, frame.geometry_version, frame.mesh_snapshot,
			frame.passes.ray_tracing.geometry_lod);
	}
	const bool diffuse_ready = scene_ready && frame.needsDiffuse() && software_->prepareDiffuse();
	auto paths = resolveLightingPaths(frame.plan, frame.passes, scene_ready, diffuse_ready);
	// Hybrid GI traces into software buffers and only needs the deferred source.
	if (!screen_->prepareTargets(lighting, paths.use_ssgi))
	{
		LOG_WARNING("SSGI", "Failed to allocate screen-space targets. Skipping SSGI.");
		paths.disableScreenDiffuse();
	}
	if (software_ && !paths.use_software_gi)
	{
		software_->invalidatePixelHistory();
	}
	return paths;
}


void IndirectDiffuse::preparePrimary(IndirectDiffuseFrame& frame, const LightingPaths& paths, const SoftwareGiReceivers& receivers,
	RayTracingScene* scene)
{
	const auto pair = [&](bool share_sky)
	{
		return software_->preparePairedPrimary(frame.camera, receivers, frame.lights, frame.sky, frame.environment, frame.passes, share_sky);
	};
	if (paths.pair_primary_rays)
	{
		frame.paired = pair(paths.share_primary_rays);
	}
	if (paths.trace_sky_irradiance)
	{
		traceSky(frame, paths, receivers, scene);
	}
	// A failed or independently traced sky cannot supply the diffuse range of the original pair.
	if (frame.paired && paths.share_primary_rays && frame.sky_result.primary.rays != frame.paired.diffuse.rays)
	{
		frame.paired = !frame.sky_result.primary ? pair(false) : PairedPrimaryRays{};
	}
}


void IndirectDiffuse::traceSky(IndirectDiffuseFrame& frame, const LightingPaths& paths, const SoftwareGiReceivers& receivers,
	RayTracingScene* scene)
{
	if (scene && !sky_initialized_)
	{
		sky_ = DiffuseSkyPass::create(device_, scene->tracer());
		sky_initialized_ = true;
	}
	if (sky_ && scene && scene->prepare(frame.draws, frame.geometry_version, frame.passes.ray_tracing.geometry_lod, nullptr, frame.mesh_snapshot))
	{
		frame.sky_result = sky_->execute(scene->geometry(), frame.camera, receivers.depth, receivers.normal,
			*receivers.geometric_normal, *frame.environment.environment, receivers.motion, frame.motion, frame.passes,
			paths.share_primary_rays, paths.hybrid_diffuse, receivers.depth_pyramid, frame.paired);
	}
	if (!frame.sky_result.texture && !sky_fallback_reported_)
	{
		LOG_WARNING("Diffuse IBL", "Ray-traced sky lighting failed, using unoccluded sky irradiance.");
	}
	sky_fallback_reported_ = !frame.sky_result.texture;
}


void IndirectDiffuse::resolve(IndirectDiffuseFrame& frame, const LightingPaths& paths, const SoftwareGiReceivers& receivers,
	const ITexture& screen_source, ITexture& lighting, ELightingModel model)
{
	if (paths.use_ssgi)
	{
		screen_->execute(frame.camera, {
			receivers.depth, receivers.normal, screen_source, receivers.base_color, receivers.material,
			*receivers.geometric_normal, receivers.emissive, receivers.specular, receivers.motion, receivers.depth_pyramid
		}, frame.motion.previous_view_projection, frame.passes.indirect_diffuse, model);
		if (!frame.plan.show_indirect)
		{
			screen_->composite(lighting);
		}
		frame.screen_output = &screenOutput(frame.plan.show_ssgi_raw);
	}

	auto primary = frame.sky_result.primary ? frame.sky_result.primary : frame.paired.diffuse;
	if (frame.paired && frame.passes.ray_tracing.pair_gi_specular_shadows)
	{
		software_->preparePairedShadows(receivers, frame.lights, frame.sky, frame.environment, frame.passes, primary, frame.paired.specular);
	}
	if (paths.use_software_gi)
	{
		frame.software_output = software_->resolve(frame.camera, receivers, frame.plan.show_indirect ? nullptr : &lighting,
			frame.lights, frame.sky, frame.passes, primary);
	}
}


const ITexture& IndirectDiffuse::screenOutput(bool raw) const
{
	return screen_->getOutput(raw);
}


const ITexture& IndirectDiffuse::debugOutput(const IndirectDiffuseFrame& frame, const ITexture& fallback) const
{
	if (frame.software_output && !frame.plan.show_gi_sky)
	{
		return *frame.software_output;
	}
	return frame.screen_output ? *frame.screen_output : fallback;
}


bool IndirectDiffuse::usedScreenTrace() const
{
	return software_ && software_->usedScreenTrace();
}


void IndirectDiffuse::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	screen_->resize(width, height, targets);
}


void IndirectDiffuse::invalidateHistory()
{
	if (software_)
	{
		software_->invalidateHistory();
	}
	screen_->invalidateHistory();
}


void IndirectDiffuse::recordSubmission(FenceValue fence)
{
	if (software_)
	{
		software_->recordSubmission(fence);
	}
	if (sky_)
	{
		sky_->recordSubmission(fence);
	}
}

}  // namespace render
