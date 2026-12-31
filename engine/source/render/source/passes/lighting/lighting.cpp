#include "lighting.hpp"
#include "pipelinejobs.hpp"

#include "diffuse/indirectdiffuse.hpp"
#include "direct/deferredlightingpass.hpp"
#include "direct/directlighting.hpp"
#include "specular/indirectspecular.hpp"
#include "framecontext.hpp"
#include "passes/geometry/geometry.hpp"
#include "rendergraph/framegraph.hpp"
#include "passes/depthpyramids.hpp"
#include "skypass.hpp"
#include "raytracing/raytracingscene.hpp"

#include "interface/commandlist.h"
#include "interface/raytracing.h"
#include "interface/raytracingselection.hpp"
#include "interface/renderdevice.h"
#include "interface/texture.h"

#include <engine/core/utility/framediagnostics.h>
#include <engine/core/utility/log.h>
#include <engine/scene/scene.h>


namespace render {

struct Lighting::Frame
{
	explicit Frame(const FrameContext& context) : inputs(context) {}

	const FrameContext& inputs;
	const RenderPassSettings& passes = inputs.settings.passes;
	ITexture& lighting() const { return inputs.resources.lighting(); }
	LightingPlan plan{};
	LightingPaths paths{};
	IndirectDiffuseFrame diffuse{ inputs.view.camera, passes, plan, inputs.prepared.motion };
	std::optional<IndirectSpecularFrame> specular;
	const ITexture* screen_depth = nullptr;
	std::optional<SoftwareGiReceivers> receivers;
	std::optional<GiGraph> gi;
	std::optional<DirectLightingBindings> direct;
	ShadowFrame shadows{};
	AmbientOcclusionFrame ao{};
	const ITexture* sky_radiance = nullptr;
	bool draw_translucency = false;
};


Lighting::Lighting(IRenderDevice& device)
	: device_(device)
{}


Lighting::~Lighting() = default;


std::unique_ptr<Lighting> Lighting::create(IRenderDevice& device, IPipelineStateManager& pipelines, const RenderSettings& settings)
{
	const auto request = readRayTracingRequest();
	if (!request)
	{
		LOG_ERROR("Ray Tracing", "Invalid BOREAL_RAY_TRACING. Expected software, auto or dxr.");
		return nullptr;
	}

	std::unique_ptr<Lighting> lighting(new Lighting(device));
	lighting->ray_selection_.requested = *request;
	// A forced DXR run must fail at startup even when the first scene has all tracing passes disabled.
	if (*request == ERayTracingRequest::kDxr && !lighting->getRayTracingScene()) return nullptr;

	PipelineJobs jobs(device.getPipelineJobs());
	jobs.schedule("Shadow pipelines", [&] { lighting->shadows_ = Shadows::create(device, pipelines); });
	jobs.schedule("Sky pipelines", [&] { lighting->sky_ = ISkyPass::create(pipelines); });

	lighting->ao_ = AmbientOcclusion::create(device, pipelines, settings.ambient_occlusion);
	lighting->direct_ = DirectLighting::create(device, pipelines);
	lighting->deferred_ = DeferredLightingPass::create(device, pipelines);
	lighting->diffuse_ = IndirectDiffuse::create(device, pipelines);
	lighting->specular_ = IndirectSpecular::create(device, pipelines);
	jobs.wait();
	if (!lighting->ao_ || !lighting->direct_ || !lighting->deferred_ || !lighting->diffuse_ ||
		!lighting->sky_ || !lighting->specular_ || !lighting->shadows_)
	{
		return nullptr;
	}
	return lighting;
}


bool Lighting::addPasses(FrameGraph& targets, const FrameContext& inputs, const GeometryFrame& geometry,
	std::optional<LightingResult>& result)
{
	auto& graph = targets.graph;
	const auto state = std::make_shared<Frame>(inputs);
	state->plan = planLighting(state->passes, inputs.settings.debug_view, inputs.settings.lighting_model, {
		.isolated_actor = inputs.prepared.isolated,
		.has_specular_brdf = inputs.prepared.specular_brdf_lut != nullptr,
		.has_radiance = inputs.prepared.environment.radiance != nullptr,
		.has_irradiance = inputs.prepared.environment.diffuse_irradiance != nullptr,
		.diffuse_ibl_intensity = inputs.prepared.lights.diffuse_ibl,
#ifndef BOREAL_DEPLOY
		.preview_sky = inputs.preview_sky,
		.preview_ao = inputs.preview_ao,
#endif
	});

	// Cover the software path and its screen-space fallback with one layout.
	auto& diffuse = state->diffuse;
	diffuse.draws = std::span(inputs.prepared.draws.opaque).first(inputs.prepared.opaque_mesh_count);
	diffuse.geometry_version = inputs.prepared.ray_geometry_version;
	diffuse.mesh_snapshot = inputs.prepared.snapshot_version;
	diffuse.setLights(inputs.prepared.lights, inputs.prepared.environment.radiance);
	const auto requested = resolveLightingPaths(state->plan, state->passes, true, diffuse.needsDiffuse());
	deferred_->declareTargets(targets, requested.output_reflection_inputs, requested.output_ssgi_source || state->plan.allow_ssgi);
	specular_->declareTargets(targets, requested.trace_reflections, requested.output_reflection_inputs || state->plan.show_reflection_debug);

	const auto paths = graph.createValue("Lighting paths");
	const auto receivers = graph.createValue("Primary rays and depth pyramids");
	const bool needs_scene = diffuse.needsSoftwareScene() || requested.trace_sky_irradiance;
	auto& gi = state->gi.emplace(GiGraph{ targets, diffuse, requested, state->paths, state->receivers, receivers, paths,
		needs_scene ? getRayTracingScene() : nullptr });
	diffuse_->initialize(gi, inputs.resources.white());

	if (!graph.addGroup("Prepare lighting", [&](RenderGraphBuilder& builder)
	{
		builder.write(paths);
	}, [this, state]
	{
		if (ray_scene_) configureTracing(state->inputs);
		state->specular.emplace(IndirectSpecularFrame{ state->inputs.view.camera, state->passes, state->plan, state->paths, state->lighting() });
		state->paths = diffuse_->prepare(*state->gi, state->lighting());
	})) return false;

	// Sorting and tile masks only need light data. Shadow slots are resolved at the deferred draw.
	const bool direct = state->plan.draw_deferred;
	if (direct && !graph.addGroup("Prepare direct lights", [&](RenderGraphBuilder& builder)
	{
		builder.read(paths);
		builder.write(targets.lights);
	}, [this, state, &inputs]
	{
		state->direct.emplace(direct_->prepare(inputs.prepared.lights.sun, inputs.prepared.lights.points,
			state->shadows.points.maps, inputs.view.camera,
			state->passes, inputs.settings.lighting_model, state->plan.view == EDebugRenderView::kDiffuseIblOnly));
	})) return false;

	// Reflection previews sample opaque lighting. Other views may need to keep shadows for translucent receivers.
	state->draw_translucency = state->passes.geometry.forward_translucency && !state->plan.show_reflection_color && !state->plan.show_reflection_debug &&
		!state->plan.isolate_lighting && !inputs.prepared.draws.translucent.empty();
	if (!shadows_->addPasses(targets, {
		inputs.prepared.lights, inputs.view.camera, inputs.prepared.draws.opaque,
		inputs.prepared.opaque_mesh_count, inputs.prepared.instance_version,
		state->draw_translucency ? static_cast<uint32_t>(inputs.prepared.draws.translucent.size()) : 0u
	}, geometry, state->passes, state->plan, state->shadows)) return false;

	if (direct && !direct_->addPasses(targets, state->direct, inputs.view.camera, inputs.prepared.lights.points,
		state->passes, state->plan.view == EDebugRenderView::kDiffuseIblOnly)) return false;

	if (!inputs.depth_pyramids.addScreenSpace(targets, requested)) return false;
	// SSR only samples geometry. Both hybrid and standalone paths can trace
	// before lighting and use the same hit texture during composition.
	if (targets.reflection_hits && !graph.addPass("Screen-space reflections", [&](RenderGraphBuilder& builder)
	{
		builder.allowParallelRecording();
		builder.read(paths);
		builder.read(targets.depth, EResourceState::kShaderResource);
		builder.read(targets.colors[1]);
		builder.read(targets.colors[2]);
		builder.read(targets.colors[4]);
		if (targets.screen_pyramid) builder.read(*targets.screen_pyramid);
		builder.write(*targets.reflection_hits, EResourceState::kRenderTarget);
	}, [this, state, &targets](RenderGraphContext& context)
	{
		specular_->traceScreen(context.commands, *state->specular, state->inputs.resources.getGBuffer(), targets.screen_depth);
	})) return false;

	if (!graph.addGroup("Lighting receivers", [&](RenderGraphBuilder& builder)
	{
		// Independent diffuse primary rays only need the prepared scene and G-buffer.
		builder.allowAsyncCrossing();
		builder.read(paths);
		if (targets.shadow_atlas) builder.read(*targets.shadow_atlas);
		if (targets.shadow_visibility) builder.read(*targets.shadow_visibility);
		if (targets.shadow_coverage) builder.read(*targets.shadow_coverage);
		targets.readGeometry(builder);
		if (targets.reflection_hits && requested.hybrid_specular) builder.read(*targets.reflection_hits);
		if (targets.screen_pyramid) builder.read(*targets.screen_pyramid);
		builder.write(receivers);
	}, [this, state, &targets]
	{
		state->screen_depth = targets.screen_depth;
		state->receivers.emplace(prepareReceivers(*state));
	})) return false;

	const auto add_deferred = [&]
	{
		const AmbientOcclusionInputs ao{ targets, diffuse.sky_result.texture, gi.sky, state->plan.preview_ao, requested.ao_for_lighting };
		if (!ao_->addPasses(inputs.view.camera, ao, state->passes)) return false;

		return graph.addPass(direct ? "DeferredLighting" : "Clear Scene Lighting", [&](RenderGraphBuilder& builder)
		{
			targets.readGeometry(builder);
			if (targets.ambient_occlusion) builder.read(*targets.ambient_occlusion);
			if (gi.sky) builder.read(*gi.sky);
			if (targets.shadow_visibility) builder.read(*targets.shadow_visibility);
			for (auto map : targets.point_shadows) builder.read(map);
			builder.read(receivers);
			if (targets.screen_pyramid) builder.read(*targets.screen_pyramid);
			if (direct) builder.read(targets.lights);
			if (targets.point_order) builder.read(*targets.point_order);
			if (targets.point_masks) builder.read(*targets.point_masks);
			if (direct) builder.read(targets.depth, EResourceState::kShaderResource);
			if (targets.reflection_ibl) builder.write(*targets.reflection_ibl, EResourceState::kRenderTarget);
			if (targets.reflection_response) builder.write(*targets.reflection_response, EResourceState::kRenderTarget);
			if (targets.ssgi_source) builder.write(*targets.ssgi_source, EResourceState::kRenderTarget);
			builder.write(targets.hdr, EResourceState::kRenderTarget);
		}, [this, state, ao](RenderGraphContext& context)
		{
			state->ao = ao_->resolve(context, ao);
			if (state->direct) state->direct->bindPointShadows(state->inputs.prepared.lights.points, state->passes.shadows);
			renderDeferred(context.commands, *state);
		});
	};
	if (!diffuse_->addPasses(gi, inputs.settings.lighting_model, add_deferred)) return false;

	const scene::DirectionalLight& sun = inputs.prepared.lights.sun;
	const bool show_sun_disk = inputs.prepared.lights.show_sun_disk && sun.enabled &&
		sun.intensity > 0.0f && sun.direction_to_light.lengthSq() > 0.0f;
	state->sky_radiance = inputs.prepared.environment.radiance;
	if (!state->sky_radiance && show_sun_disk)
	{
		state->sky_radiance = &inputs.resources.black();
	}
	if (state->passes.geometry.sky && !state->plan.isolate_lighting && state->sky_radiance)
	{
		if (!graph.addPass("Sky", [&](RenderGraphBuilder& builder)
		{
			builder.read(targets.depth, EResourceState::kDepthWrite);
			builder.read(targets.hdr);
			builder.write(targets.hdr, EResourceState::kRenderTarget);
		}, [this, state, show_sun_disk, &sun, &targets](RenderGraphContext& context)
		{
			sky_->record(context.commands, state->inputs.view.camera, context.getTexture(targets.depth), context.getTexture(targets.hdr),
				*state->sky_radiance, show_sun_disk ? &sun : nullptr);
		})) return false;
	}

	if (requested.trace_software_specular && diffuse_->sharedSoftwarePass() &&
		!diffuse_->sharedSoftwarePass()->addTrace(gi, true)) return false;
	const auto specular = graph.createValue("Specular lighting");
	if (!graph.addGroup("Indirect specular", [&](RenderGraphBuilder& builder)
	{
		builder.read(receivers);
		if (targets.screen_pyramid) builder.read(*targets.screen_pyramid);
		if (targets.shadow_atlas) builder.read(*targets.shadow_atlas);
		if (targets.shadow_coverage) builder.read(*targets.shadow_coverage);
		builder.read(targets.hdr);
		if (targets.reflection_ibl) builder.read(*targets.reflection_ibl);
		if (targets.reflection_response) builder.read(*targets.reflection_response);
		if (targets.reflection_hits) builder.read(*targets.reflection_hits);
		if (gi.specular) builder.read(*gi.specular);
		if (gi.diffuse) builder.read(*gi.diffuse);
		if (gi.screen) builder.read(*gi.screen);
		builder.write(specular);
	}, [state] { state->specular->software_output = state->gi->specular_result; })) return false;

	targets.indirect_outputs = { gi.sky, gi.screen, gi.diffuse, gi.specular };
	if (targets.reflection_color && !graph.addPass("Reflection composite", [&](RenderGraphBuilder& builder)
	{
		builder.read(specular);
		if (gi.specular) builder.read(*gi.specular);
		builder.read(targets.hdr, EResourceState::kShaderResource);
		if (targets.reflection_ibl) builder.read(*targets.reflection_ibl);
		if (targets.reflection_response) builder.read(*targets.reflection_response);
		if (targets.reflection_hits) builder.read(*targets.reflection_hits, EResourceState::kShaderResource);
		builder.write(*targets.reflection_color, EResourceState::kRenderTarget);
	}, [this, state](RenderGraphContext& context)
	{
		const auto& black = state->inputs.resources.black();
		const auto* ibl = deferred_->getSpecularIbl();
		const auto* response = deferred_->getSpecularResponse();
		specular_->composite(context.commands, *state->specular, ibl ? *ibl : black, response ? *response : black);
	})) return false;

	return graph.addGroup("Resolve lighting", [&](RenderGraphBuilder& builder)
	{
		builder.read(specular);
		builder.read(targets.hdr);
		targets.readReflections(builder);
		builder.write(targets.scene_color);
	}, [this, state, &result, &targets]
	{
		result.emplace(finish(*state));
		targets.postprocess_color = &result->postprocess_color;
	});
}


LightingResult Lighting::finish(Frame& frame)
{
	const auto& inputs = frame.inputs;
	ITexture& color = frame.specular->composite_output ? *frame.specular->composite_output : frame.lighting();
#ifndef BOREAL_DEPLOY
	if (ray_scene_)
	{
		ray_scene_->tracer().finishStats();
	}
#endif

	return {
		.scene_color = color,
		.postprocess_color = frame.plan.show_indirect ?
			diffuse_->debugOutput(frame.diffuse, inputs.resources.black()) : color,
		.reflection_preview = frame.plan.show_reflections && frame.specular->hits ? *frame.specular->hits : frame.lighting(),
		.plan = frame.plan,
		.paths = frame.paths,
		.shadows = frame.shadows,
		.ao = frame.ao,
		.draw_translucency = frame.draw_translucency,
#ifndef BOREAL_DEPLOY
		.debug = {
			.direct_lighting = *direct_,
			.deferred = *deferred_,
			.indirect_diffuse = *diffuse_,
			.lighting_hdr = frame.lighting(),
			.sky_irradiance = frame.diffuse.sky_result.texture,
			.sky_radiance = frame.sky_radiance,
			.software_gi_output = frame.diffuse.software_output,
			.hybrid_diffuse_active = frame.diffuse.software_output && diffuse_->usedScreenTrace(),
			.ray_pairing = getRayPairingStatus(frame.passes.ray_tracing, frame.paths, frame.diffuse.shadow_pairing,
				frame.diffuse.primary_pair_recorded, bool(frame.diffuse.paired.specular.sun), bool(frame.diffuse.paired.specular.point)),
			.reflection_hits = frame.specular->hits,
			.software_specular = frame.specular->software_output,
			.reflection_composite = frame.specular->composite_output,
			.early_ssr = frame.specular->early_ssr,
			.composite_ssr = frame.specular->composite_ssr
		}
#endif
	};
}


SoftwareGiReceivers Lighting::prepareReceivers(Frame& frame)
{
	const auto& inputs = frame.inputs;
	const auto gbuffer = inputs.resources.getGBuffer();
	SoftwareGiReceivers gi_receivers{
		gbuffer.depth, gbuffer.normal, gbuffer.base_color, gbuffer.material,
		gbuffer.emissive, gbuffer.specular, gbuffer.motion,
		&gbuffer.geometric_normal, deferred_->getSpecularResponse(),
		frame.passes.ray_tracing.sun_csm ? frame.shadows.sun : nullptr,
	};
	gi_receivers.diffuse_screen_source = frame.paths.hybrid_diffuse ? deferred_->getSsgiSourceLighting() : nullptr;
	gi_receivers.depth_pyramid = frame.paths.ssgi_hierarchy ? frame.screen_depth : nullptr;
	specular_->preparePrimary(*frame.specular, gi_receivers, frame.screen_depth);
	return gi_receivers;
}


void Lighting::renderDeferred(ICommandList& commands, const Frame& frame)
{
	const auto& inputs = frame.inputs;
	if (frame.direct)
	{
		const auto gbuffer = inputs.resources.getGBuffer();
		const DeferredLightingInputs lighting_inputs = {
			gbuffer.depth, gbuffer.base_color,
			gbuffer.normal, gbuffer.material, gbuffer.geometric_normal, gbuffer.emissive, gbuffer.specular,
			frame.ao.used_for_lighting ? *frame.ao.visibility : inputs.resources.white(),
			frame.shadows.visibilityOr(inputs.resources.white()),
			inputs.resources.white(),
			inputs.resources.blackCube(),
			inputs.prepared.environment.diffuse_irradiance,
			frame.diffuse.sky_result.texture,
			inputs.prepared.environment.specular_radiance,
			inputs.prepared.specular_brdf_lut,
			*frame.direct, inputs.prepared.lights.diffuse_ibl,
		};

		deferred_->record(commands,
			inputs.view.camera, lighting_inputs,
			frame.lighting(), frame.passes, frame.plan.view);
	}
	else
	{
		ITexture& lighting = frame.lighting();
		commands.clearRenderTarget(lighting, 0.0f, 0.0f, 0.0f, 0.0f);
	}
}


RayTracingScene* Lighting::getRayTracingScene()
{
	if (ray_selection_.active == ERayTracingBackend::kPending)
	{
		ray_scene_ = RayTracingScene::create(device_, &ray_selection_);
	}
	return ray_scene_.get();
}


void Lighting::configureTracing(const FrameContext& inputs)
{
	ray_scene_->configure(inputs.settings.passes.ray_tracing);
#ifndef BOREAL_DEPLOY
	ray_scene_->tracer().beginStats(inputs.trace_stats, core::FrameDiagnostics::current(), inputs.traversal_stats);
#endif
}


void Lighting::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	diffuse_->resize(width, height, targets);
}


void Lighting::invalidateHistory()
{
	ao_->invalidateHistory();
	diffuse_->invalidateHistory();
}


void Lighting::recordSubmission(FenceValue fence)
{
	shadows_->recordSubmission(fence);
	ao_->recordSubmission(fence);
	if (ray_scene_)
	{
		ray_scene_->recordSubmission(fence);
	}
	diffuse_->recordSubmission(fence);
	direct_->recordSubmission(fence);
	deferred_->recordSubmission(fence);
}


bool Lighting::setAmbientOcclusion(EAmbientOcclusion method)
{
	return ao_->setImplementation(method);
}


#ifndef BOREAL_DEPLOY
std::span<const DirectionalShadowVolume> Lighting::getDirectionalShadowVolumes() const
{
	return shadows_->getVolumes();
}


std::optional<PointLightCullingStats> Lighting::getPointLightCullingStats() const
{
	return direct_->getPointLightCullingStats();
}


std::optional<RayTraceStats> Lighting::getRayTraceStats() const
{
	return ray_scene_ ? ray_scene_->tracer().getStats() : std::nullopt;
}


std::optional<BvhStats> Lighting::getBvhStats() const
{
	return ray_scene_ ? ray_scene_->getBvhStats() : std::nullopt;
}
#endif

}  // namespace render
