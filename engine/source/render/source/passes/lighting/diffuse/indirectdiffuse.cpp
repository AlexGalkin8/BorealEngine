#include "indirectdiffuse.hpp"
#include "pipelinestatemanager.hpp"
#include "renderscene.hpp"

#include "screenspaceglobalilluminationpass.hpp"
#include "passes/lighting/pointlightorder.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>

#include <algorithm>
#include <utility>


namespace render {

void IndirectDiffuseFrame::setLights(const FrameLights& sources, const ITexture* radiance)
{
	const float intensity = sources.diffuse_ibl;
	sky = { (passes.indirect_diffuse.sky_bounce || plan.show_gi_sky) ? radiance : nullptr, intensity, plan.show_gi_sky };
	environment = { radiance, intensity };
	if (plan.wants_software_gi || plan.wants_software_specular)
	{
		const auto& points = sources.points;
		const auto light = std::ranges::find_if(points, isPointLightActive);
		lights = SoftwareGiPass::makeLights(light != points.end() ? &*light : nullptr, sources.sun, passes.shadows.directional);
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
#ifndef BOREAL_DEPLOY
	const uint64_t revision = pipelines_.getShaderReloadRevision();
	if (revision != shader_reload_revision_)
	{
		shader_reload_revision_ = revision;
		software_initialized_ = software_ != nullptr;
		sky_initialized_ = sky_ != nullptr;
		if (software_) software_->retryFailedPipelines();
		if (sky_) sky_->retryFailedPipelines();
	}
#endif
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
	const bool diffuse_ready = scene_ready && frame.needsDiffuse() && software_->prepareDiffuse(gi);
	auto paths = resolveLightingPaths(frame.plan, frame.passes, scene_ready, diffuse_ready);
	if (screen_->prepareTargets(lighting, paths.use_ssgi))
	{
		failed_ssgi_size_.reset();
	}
	else
	{
		const std::pair size{ lighting.getWidth(), lighting.getHeight() };
		if (failed_ssgi_size_ != size)
		{
			LOG_WARNING("SSGI", "Failed to allocate screen-space targets for {}x{}. Skipping SSGI.", size.first, size.second);
			failed_ssgi_size_ = size;
		}
		paths.disableScreenDiffuse();
	}
	if (software_ && !paths.use_software_gi) software_->invalidatePixelHistory();
	if (software_ && !paths.trace_software_specular) software_->invalidateSpecularHistory();
	if (paths.trace_sky_irradiance)
	{
		gi.sky_ready = sky_ && gi.scene && gi.scene->prepare(frame.draws, frame.geometry_version, lod, nullptr, frame.mesh_snapshot);
		if (!gi.sky_ready && !sky_fallback_reported_)
			LOG_WARNING("Diffuse IBL", "Ray-traced sky unavailable, using unoccluded sky irradiance.");
	}
	sky_fallback_reported_ = paths.trace_sky_irradiance && !gi.sky_ready;
	return paths;
}


bool IndirectDiffuse::addPasses(GiGraph& gi, ELightingModel model, const std::function<bool()>& add_deferred)
{
	if (gi.requested.share_primary_rays && !sky_) gi.requested.share_primary_rays = false;
	if (gi.requested.pair_primary_rays && software_ && !software_->addPairedPrimary(gi)) return false;

	DiffusePrimaryBatches batches;
	batches.add_deferred = [&]
	{
		return add_deferred() && (!gi.frame.plan.allow_ssgi || screen_->addPasses(gi, model));
	};
	if (gi.requested.trace_sky_irradiance && sky_ && gi.scene && !sky_->addPasses(gi, batches)) return false;
	if (!batches.add_sky && !batches.add_deferred()) return false;
	if (software_ && gi.requested.use_software_gi)
	{
		if (gi.specular_scratch && gi.frame.passes.ray_tracing.pair_gi_specular_shadows &&
			!software_->addPairedShadows(gi)) return false;
		if (!software_->addTrace(gi, false, batches.add_sky ? &batches : nullptr)) return false;
	}
	if (batches.add_sky && !gi.diffuse)
	{
		// Software GI pipelines unavailable. The sky and screen-space fallback still need every window.
		for (uint32_t first = batches.step; first < batches.samples; first += batches.step)
		{
			if (!batches.add_sky(first)) return false;
		}
		return batches.add_deferred();
	}
	return true;
}


const ITexture& IndirectDiffuse::screenOutput(bool raw) const
{
	return screen_->getOutput(raw);
}


const ITexture& IndirectDiffuse::debugOutput(const IndirectDiffuseFrame& frame, const ITexture& fallback) const
{
	if (frame.software_output)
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
