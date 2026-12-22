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


void IndirectDiffuse::initialize(GiGraph& gi, const ITexture& white)
{
	if (!gi.scene) return;
	if (gi.frame.needsSoftwareScene() && !software_initialized_)
	{
		software_ = SoftwareGiPass::create(device_, pipelines_, white, *gi.scene);
		software_initialized_ = true;
	}
	if (gi.requested.trace_sky_irradiance && !sky_initialized_)
	{
		sky_ = DiffuseSkyPass::create(device_, gi.scene->tracer());
		sky_initialized_ = true;
	}
}


LightingPaths IndirectDiffuse::prepare(GiGraph& gi, const ITexture& lighting)
{
	auto& frame = gi.frame;
	const auto lod = frame.passes.ray_tracing.geometry_lod;
	const bool scene_ready = gi.scene && frame.needsSoftwareScene() && software_ &&
		software_->prepareScene(frame.draws, frame.geometry_version, frame.mesh_snapshot, lod);
	const bool diffuse_ready = scene_ready && frame.needsDiffuse() && software_->prepareDiffuse();
	auto paths = resolveLightingPaths(frame.plan, frame.passes, scene_ready, diffuse_ready);
	if (!screen_->prepareTargets(lighting, paths.use_ssgi))
	{
		LOG_WARNING("SSGI", "Failed to allocate screen-space targets. Skipping SSGI.");
		paths.disableScreenDiffuse();
	}
	if (software_ && !paths.use_software_gi) software_->invalidatePixelHistory();
	if (software_ && !paths.trace_software_specular) software_->invalidateSpecularHistory();
	if (paths.trace_sky_irradiance)
	{
		gi.sky_ready = sky_ && gi.scene && gi.scene->prepare(frame.draws, frame.geometry_version, lod, nullptr, frame.mesh_snapshot);
		if (!gi.sky_ready && !sky_fallback_reported_)
			LOG_WARNING("Diffuse IBL", "Ray-traced sky unavailable, using unoccluded sky irradiance.");
		sky_fallback_reported_ = !gi.sky_ready;
	}
	return paths;
}


bool IndirectDiffuse::addPrimary(GiGraph& gi)
{
	if (gi.requested.share_primary_rays && !sky_) gi.requested.share_primary_rays = false;
	if (gi.requested.pair_primary_rays && software_ && !software_->addPairedPrimary(gi)) return false;
	return !gi.requested.trace_sky_irradiance || !sky_ || !gi.scene || sky_->addPasses(gi);
}


bool IndirectDiffuse::addDiffuse(GiGraph& gi, ELightingModel model)
{
	if (gi.frame.plan.allow_ssgi && !screen_->addPasses(gi, model)) return false;
	if (!software_ || !gi.requested.use_software_gi) return true;
	if (gi.specular_scratch && gi.frame.passes.ray_tracing.pair_gi_specular_shadows &&
		!software_->addPairedShadows(gi)) return false;
	return software_->addTrace(gi, false);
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
