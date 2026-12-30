#include "lightingplan.hpp"


namespace render {

LightingPlan planLighting(const RenderPassSettings& passes, EDebugRenderView output, ELightingModel model,
	const LightingInputs& inputs)
{
	using View = EDebugRenderView;
	LightingPlan plan{};
#ifndef BOREAL_DEPLOY
	plan.show_reflection_sources = output == View::kReflectionSources;
	plan.show_software_specular = output == View::kSoftwareSpecularContribution;
#endif
	plan.show_reflection_debug = plan.show_reflection_sources || plan.show_software_specular;
	const auto view = plan.show_reflection_debug ? View::kFinal : output;
	plan.view = view;
	plan.show_reflection_color = view == View::kScreenSpaceReflectionColor;
	plan.show_reflections = plan.show_reflection_color || view == View::kScreenSpaceReflectionHits;
	plan.show_ssgi_raw = view == View::kSsgiRaw;
	plan.show_gi_sky = view == View::kSoftwareGiSkyBounce;
	const bool raw_gi = view == View::kSoftwareGiRaw;
	plan.show_indirect = plan.show_ssgi_raw || plan.show_gi_sky || raw_gi || view == View::kIndirectOnly;
	plan.isolate_lighting = plan.show_indirect || view == View::kDirectOnly || view == View::kDiffuseIblOnly;

	plan.draw_deferred = passes.direct.enabled && !plan.show_gi_sky;
	// These isolated views have no sun, point light or translucent receivers.
	plan.allow_direct_shadows = !plan.show_gi_sky && view != View::kDiffuseIblOnly;
	const bool deferred = passes.direct.enabled && passes.geometry.gbuffer;
	const bool pbr = deferred && model == ELightingModel::kPBR;
	plan.use_indirect = deferred && passes.indirect_diffuse.enabled && (plan.show_indirect || view == View::kFinal || view == View::kLightingHDR);
	plan.software_requested = passes.indirect_diffuse.software_gi || plan.show_gi_sky;
	plan.wants_software_gi = plan.use_indirect && plan.software_requested && pbr && !inputs.isolated_actor && !plan.show_ssgi_raw;
	plan.allow_ssgi = plan.use_indirect && !plan.show_gi_sky && !raw_gi && passes.indirect_diffuse.ssgi;

	plan.can_composite_reflections = pbr && view == View::kFinal && inputs.has_specular_brdf;
	plan.wants_ssr = plan.can_composite_reflections && passes.indirect_specular.ssr;
	plan.wants_software_specular = plan.can_composite_reflections && passes.indirect_specular.software_specular &&
		inputs.has_radiance && !inputs.isolated_actor;

	plan.can_trace_sky = pbr && passes.indirect_diffuse.sky_visibility && !inputs.isolated_actor && inputs.has_radiance;
	plan.light_diffuse_ibl = pbr && (inputs.has_irradiance || plan.can_trace_sky) && inputs.diffuse_ibl_intensity > 0.0f;
	plan.show_diffuse_ibl = view == View::kFinal || view == View::kLightingHDR || plan.show_reflection_color || view == View::kDiffuseIblOnly;
	// Traced sky includes geometric visibility. Keep an AO fallback only when a diffuse environment exists.
	const bool ao = passes.ambient_occlusion.enabled && passes.geometry.gbuffer;
	plan.preview_ao = ao && (inputs.preview_ao || view == View::kAmbientOcclusion);
	plan.can_apply_ao = ao && inputs.has_irradiance;
	plan.preview_sky = inputs.preview_sky || view == View::kDiffuseSkyRaw || view == View::kDiffuseSkyHdr;
	return plan;
}


void LightingPaths::disableScreenDiffuse()
{
	output_ssgi_source = false;
	use_ssgi = false;
	hybrid_diffuse = false;
	screen_trace_sky = false;
	ssgi_hierarchy = false;
}


LightingPaths resolveLightingPaths(const LightingPlan& plan, const RenderPassSettings& passes,
	bool scene_ready, bool diffuse_ready)
{
	LightingPaths paths{};
	paths.use_software_gi = plan.wants_software_gi && scene_ready && diffuse_ready;
	paths.trace_software_specular = plan.wants_software_specular && scene_ready;
	paths.output_reflection_inputs = plan.wants_ssr || paths.trace_software_specular ||
		(plan.show_reflection_sources && plan.can_composite_reflections);
	paths.trace_reflections = plan.show_reflections || plan.wants_ssr;
	paths.hybrid_specular = passes.indirect_specular.ssr_fallback && paths.trace_software_specular && plan.wants_ssr;

	paths.use_ssgi = !paths.use_software_gi && plan.allow_ssgi;
	const auto& diffuse = passes.indirect_diffuse;
	const bool screen_hits = diffuse.usesScreenReuse() && !plan.show_gi_sky;
	paths.hybrid_diffuse = paths.use_software_gi && screen_hits;
	// The sky views need the same occluders as Final, without allocating the GI lighting pass.
	const bool sky_view = plan.view == EDebugRenderView::kDiffuseSkyRaw || plan.view == EDebugRenderView::kDiffuseSkyHdr;
	paths.screen_trace_sky = plan.can_trace_sky && screen_hits && (paths.use_software_gi || (sky_view && diffuse.enabled));
	paths.output_ssgi_source = paths.use_ssgi || paths.hybrid_diffuse;
	paths.ssgi_hierarchy = (paths.output_ssgi_source || paths.screen_trace_sky) && diffuse.ssgi_trace_method == ESsgiTraceMethod::kFidelityFxSssr;
	paths.ssr_hierarchy = paths.trace_reflections && passes.indirect_specular.ssr_trace_method == ESsgiTraceMethod::kFidelityFxSssr;

	paths.use_diffuse_ibl = plan.light_diffuse_ibl && (plan.show_diffuse_ibl || paths.output_ssgi_source);
	paths.ao_for_lighting = plan.can_apply_ao && paths.use_diffuse_ibl;
	paths.share_primary_rays = plan.can_trace_sky && paths.use_software_gi;
	paths.trace_sky_irradiance = plan.can_trace_sky && (paths.use_diffuse_ibl || plan.preview_sky || paths.use_software_gi);
	paths.pair_primary_rays = paths.use_software_gi && paths.trace_software_specular &&
		(passes.ray_tracing.pair_gi_specular_primary_rays || passes.ray_tracing.pair_gi_specular_shadows);
	return paths;
}

#ifndef BOREAL_DEPLOY
RayPairingStatus getRayPairingStatus(const RayTracingSettings& settings, const LightingPaths& paths,
	const ShadowPairingPlan& shadows, bool primary_recorded, bool sun_recorded, bool point_recorded)
{
	using enum ERayPairingState;
	RayPairingStatus result{};
	if (!settings.pair_gi_specular_primary_rays && !settings.pair_gi_specular_shadows) return result;
	if (primary_recorded) result.primary = kPaired;
	else if (!paths.use_software_gi) result.primary = kMissingDiffuse;
	else if (!paths.trace_software_specular) result.primary = kMissingSpecular;
	else result.primary = kNotRecorded;
	if (!settings.pair_gi_specular_shadows) return result;

	const auto shadow = [&](bool recorded, bool source, bool csm)
	{
		if (recorded) return kPaired;
		if (!primary_recorded) return kMissingPrimary;
		if (shadows.sky_only) return kSkyOnly;
		if (shadows.reproject) return kReprojection;
		if (shadows.hit_cache) return kHitCache;
		if (!source) return kNoShadowSource;
		return csm ? kSunCsm : kNotRecorded;
	};
	result.sun = shadow(sun_recorded, shadows.sun_shadows, shadows.sun_csm);
	result.point = shadow(point_recorded, shadows.point_shadows, false);
	return result;
}
#endif

}  // namespace render
