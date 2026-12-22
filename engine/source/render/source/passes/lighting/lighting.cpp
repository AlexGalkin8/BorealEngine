#include "lighting.hpp"

#include "diffuse/indirectdiffuse.hpp"
#include "direct/deferredlightingpass.hpp"
#include "direct/directlighting.hpp"
#include "specular/indirectspecular.hpp"
#include "framecontext.hpp"
#include "passes/depthpyramids.hpp"
#include "passes/skypass.hpp"
#include "raytracing/raytracingscene.hpp"

#include "interface/commandlist.h"
#include "interface/raytracing.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"

#include <engine/scene/scene.h>


namespace render {

struct Lighting::Frame
{
	const FrameContext& inputs;
	const RenderPassSettings& passes = inputs.settings.passes;
	ITexture& lighting = inputs.resources.lighting();
	LightingPlan plan{};
	LightingPaths paths{};
	IndirectDiffuseFrame diffuse{ inputs.view.camera, passes, plan, inputs.prepared.motion };
	IndirectSpecularFrame specular{ inputs.view.camera, passes, plan, paths, lighting };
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
	std::unique_ptr<Lighting> lighting(new Lighting(device));
	lighting->ao_ = AmbientOcclusion::create(device, pipelines, settings.ambient_occlusion);
	if (!lighting->ao_)
	{
		return nullptr;
	}
	lighting->direct_ = DirectLighting::create(device, pipelines);
	if (!lighting->direct_)
	{
		return nullptr;
	}
	lighting->deferred_ = DeferredLightingPass::create(device, pipelines);
	if (!lighting->deferred_)
	{
		return nullptr;
	}
	lighting->diffuse_ = IndirectDiffuse::create(device, pipelines);
	if (!lighting->diffuse_)
	{
		return nullptr;
	}
	lighting->sky_ = ISkyPass::create(device, pipelines);
	if (!lighting->sky_)
	{
		return nullptr;
	}
	lighting->specular_ = IndirectSpecular::create(device, pipelines);
	if (!lighting->specular_)
	{
		return nullptr;
	}
	lighting->shadows_ = Shadows::create(device, pipelines);
	if (!lighting->shadows_)
	{
		return nullptr;
	}
	return lighting;
}


LightingResult Lighting::execute(const FrameContext& inputs, const GpuMeshCullingOutput* gpu_meshes)
{
#ifndef BOREAL_DEPLOY
	++trace_frame_;
#endif
	if (ray_scene_)
	{
		configureTracing(inputs);
	}

	Frame frame{ inputs };
	prepare(frame);
	renderShadows(frame, gpu_meshes);
	const SoftwareGiReceivers receivers = prepareReceivers(frame);
	renderDeferred(frame);
	const ITexture* source = deferred_->getSsgiSourceLighting();
	diffuse_->resolve(frame.diffuse, frame.paths, receivers, source ? *source : inputs.resources.black(),
		frame.lighting, inputs.settings.lighting_model);
	renderSky(frame);
	ITexture& color = renderReflections(frame, receivers);
#ifndef BOREAL_DEPLOY
	if (ray_scene_)
	{
		ray_scene_->tracer().finishStats();
	}
#endif

	return {
		.scene_color = color,
		.postprocess_color = frame.plan.show_indirect ?
			diffuse_->debugOutput(frame.diffuse, frame.plan.show_gi_sky ? frame.lighting : inputs.resources.black()) : color,
		.reflection_preview = frame.plan.show_reflections && frame.specular.hits ? *frame.specular.hits : frame.lighting,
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
			.lighting_hdr = frame.lighting,
			.sky_irradiance = frame.diffuse.sky_result.texture,
			.sky_radiance = frame.sky_radiance,
			.software_gi_output = frame.diffuse.software_output,
			.hybrid_diffuse_active = frame.diffuse.software_output && diffuse_->usedScreenTrace(),
			.reflection_hits = frame.specular.hits,
			.software_specular = frame.specular.software_output,
			.reflection_composite = frame.specular.composite_output,
			.early_ssr = frame.specular.early_ssr,
			.composite_ssr = frame.specular.composite_ssr
		}
#endif
	};
}


void Lighting::prepare(Frame& frame)
{
	const auto& inputs = frame.inputs;
	bool preview_sky = false;
#ifndef BOREAL_DEPLOY
	preview_sky = inputs.preview_sky;
#endif
	frame.plan = planLighting(frame.passes, inputs.settings.debug_view, inputs.settings.lighting_model, {
		inputs.prepared.isolated, inputs.prepared.specular_brdf_lut != nullptr, inputs.prepared.environment.radiance != nullptr,
		inputs.prepared.environment.diffuse_irradiance != nullptr, inputs.scene.getDiffuseIblIntensity(), preview_sky
	});

	auto& diffuse = frame.diffuse;
	diffuse.draws = std::span(inputs.prepared.draws.opaque).first(inputs.prepared.opaque_mesh_count);
	diffuse.geometry_version = inputs.prepared.ray_geometry_version;
	diffuse.mesh_snapshot = inputs.prepared.snapshot_version;
	diffuse.setLights(inputs.scene, inputs.prepared.environment.radiance);
	frame.paths = diffuse_->prepare(diffuse, diffuse.needsSoftwareScene() ? getRayTracingScene(inputs) : nullptr,
		inputs.resources.white(), frame.lighting);

	auto& paths = frame.paths;
	deferred_->prepareTargets(frame.lighting, paths.output_reflection_inputs, paths.output_ssgi_source);
	if (paths.output_reflection_inputs && !deferred_->getSpecularIbl())
	{
		paths.disableReflections();
	}
	if (paths.output_ssgi_source && !deferred_->getSsgiSourceLighting())
	{
		paths.disableScreenDiffuse();
	}
}


void Lighting::renderShadows(Frame& frame, const GpuMeshCullingOutput* gpu_meshes)
{
	const auto& inputs = frame.inputs;
	// Reflection previews sample opaque lighting. Other views may need to keep shadows for translucent receivers.
	frame.draw_translucency = frame.passes.geometry.forward_translucency && !frame.plan.show_reflection_color && !frame.plan.show_reflection_debug &&
		!frame.plan.isolate_lighting && !inputs.prepared.draws.translucent.empty();
	frame.shadows = shadows_->execute({
		inputs.scene, inputs.view.camera, inputs.gbuffer.depth, inputs.gbuffer.normal, inputs.prepared.draws.opaque,
		inputs.prepared.opaque_mesh_count, inputs.prepared.instance_version, gpu_meshes,
		frame.draw_translucency ? static_cast<uint32_t>(inputs.prepared.draws.translucent.size()) : 0u
	}, frame.passes, frame.plan.view);
}


SoftwareGiReceivers Lighting::prepareReceivers(Frame& frame)
{
	const auto& inputs = frame.inputs;
	const auto depth = inputs.depth_pyramids.buildScreenSpace(inputs.gbuffer.depth, frame.paths);
	SoftwareGiReceivers gi_receivers{
		inputs.gbuffer.depth, inputs.gbuffer.normal, inputs.gbuffer.base_color, inputs.gbuffer.material,
		inputs.gbuffer.emissive, inputs.gbuffer.specular, inputs.gbuffer.motion,
		&inputs.gbuffer.geometric_normal, deferred_->getSpecularResponse(),
		frame.passes.ray_tracing.sun_csm ? frame.shadows.sun : nullptr,
	};
	gi_receivers.diffuse_screen_source = frame.paths.hybrid_diffuse ? deferred_->getSsgiSourceLighting() : nullptr;
	gi_receivers.depth_pyramid = depth.ssgi;
	specular_->preparePrimary(frame.specular, gi_receivers, depth.ssr);
	diffuse_->preparePrimary(frame.diffuse, frame.paths, gi_receivers,
		frame.paths.trace_sky_irradiance ? getRayTracingScene(inputs) : nullptr);
	frame.ao = ao_->execute(inputs.view.camera, { inputs.gbuffer.depth, inputs.gbuffer.normal, inputs.gbuffer.material, inputs.gbuffer.motion },
		frame.passes, frame.plan.view, frame.paths.use_diffuse_ibl, frame.diffuse.sky_result.texture);
	return gi_receivers;
}


void Lighting::renderDeferred(const Frame& frame)
{
	const auto& inputs = frame.inputs;
	if (frame.passes.direct.enabled && !frame.plan.show_gi_sky)
	{
		const auto direct = direct_->prepare(inputs.scene.getDirectionalLight(), inputs.scene.getPointLights(),
			frame.shadows.points.maps, inputs.view.camera, frame.lighting.getWidth(), frame.lighting.getHeight(),
			frame.passes, inputs.settings.lighting_model, frame.plan.view == EDebugRenderView::kDiffuseIblOnly);
		const DeferredLightingInputs lighting_inputs = {
			inputs.gbuffer.depth, inputs.gbuffer.base_color,
			inputs.gbuffer.normal, inputs.gbuffer.material, inputs.gbuffer.geometric_normal, inputs.gbuffer.emissive, inputs.gbuffer.specular,
			frame.ao.outputOr(inputs.resources.white()),
			frame.shadows.visibilityOr(inputs.resources.white()),
			inputs.resources.white(),
			inputs.resources.blackCube(),
			inputs.prepared.environment.diffuse_irradiance,
			frame.diffuse.sky_result.texture,
			inputs.prepared.environment.specular_radiance,
			inputs.prepared.specular_brdf_lut,
			direct, inputs.scene.getDiffuseIblIntensity(),
		};

		deferred_->execute(
			inputs.view.camera, lighting_inputs,
			frame.lighting, frame.passes, frame.plan.view);
	}
	else
	{
		ITexture& lighting = frame.lighting;
		ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Clear Scene Lighting");
		commands.requireTextureState(lighting, EResourceState::kRenderTarget);
		commands.clearRenderTarget(lighting, 0.0f, 0.0f, 0.0f, 0.0f);
		commands.requireTextureState(lighting, EResourceState::kShaderResource);
		device_.submitCommandList(commands);
	}
}


void Lighting::renderSky(Frame& frame)
{
	const auto& inputs = frame.inputs;
	const scene::DirectionalLight& sun = inputs.scene.getDirectionalLight();
	const bool show_sun_disk = inputs.scene.showsSunDisk() && inputs.scene.hasDirectionalLight() && sun.enabled &&
		sun.intensity > 0.0f && sun.direction_to_light.lengthSq() > 0.0f;
	frame.sky_radiance = inputs.prepared.environment.radiance;
	if (!frame.sky_radiance && show_sun_disk)
	{
		frame.sky_radiance = &inputs.resources.black();
	}
	if (frame.passes.geometry.sky && !frame.plan.isolate_lighting && frame.sky_radiance)
	{
		sky_->execute(inputs.view.camera, inputs.gbuffer.depth, frame.lighting, *frame.sky_radiance, show_sun_disk ? &sun : nullptr);
	}
}


ITexture& Lighting::renderReflections(Frame& frame, const SoftwareGiReceivers& gi_receivers)
{
	const auto& inputs = frame.inputs;
	const SpecularTraceInputs trace{
		diffuse_->sharedSoftwarePass(), frame.diffuse.lights, frame.diffuse.environment, frame.diffuse.paired.specular
	};
	const ITexture* ibl = deferred_->getSpecularIbl();
	const ITexture* response = deferred_->getSpecularResponse();
	return specular_->resolve(frame.specular, gi_receivers, trace,
		ibl ? *ibl : inputs.resources.black(), response ? *response : inputs.resources.black());
}


RayTracingScene* Lighting::getRayTracingScene(const FrameContext& inputs)
{
	if (!ray_scene_initialized_)
	{
		ray_scene_ = RayTracingScene::create(device_);
		ray_scene_initialized_ = true;
		if (ray_scene_)
		{
			configureTracing(inputs);
		}
	}
	return ray_scene_.get();
}


void Lighting::configureTracing(const FrameContext& inputs)
{
	ray_scene_->configure(inputs.settings.passes.ray_tracing);
#ifndef BOREAL_DEPLOY
	ray_scene_->tracer().beginStats(inputs.trace_stats, trace_frame_, inputs.traversal_stats);
#endif
}


void Lighting::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	shadows_->resize(width, height, targets);
	ao_->resize(width, height, targets);
	diffuse_->resize(width, height, targets);
	deferred_->resize(width, height, targets);
	specular_->resize(width, height, targets);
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


bool Lighting::setAmbientOcclusion(EAmbientOcclusion method, uint32_t width, uint32_t height)
{
	return ao_->setImplementation(method, width, height);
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
