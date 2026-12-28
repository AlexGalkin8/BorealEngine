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
	const bool screen_hits = diffuse.ssgi_fallback && diffuse.bounces == 1 && diffuse.sky_bounce && !plan.show_gi_sky;
	paths.hybrid_diffuse = paths.use_software_gi && screen_hits;
	// The sky views need the same occluders as Final, without allocating the GI lighting pass.
	const bool sky_view = plan.view == EDebugRenderView::kDiffuseSkyRaw || plan.view == EDebugRenderView::kDiffuseSkyHdr;
	paths.screen_trace_sky = plan.can_trace_sky && screen_hits && (paths.use_software_gi || (sky_view && diffuse.enabled && diffuse.software_gi));
	paths.output_ssgi_source = paths.use_ssgi || paths.hybrid_diffuse;
	paths.ssgi_hierarchy = (paths.output_ssgi_source || paths.screen_trace_sky) && diffuse.ssgi_trace_method == ESsgiTraceMethod::kFidelityFxSssr;
	paths.ssr_hierarchy = paths.trace_reflections && passes.indirect_specular.ssr_trace_method == ESsgiTraceMethod::kFidelityFxSssr;

	paths.use_diffuse_ibl = plan.light_diffuse_ibl && (plan.show_diffuse_ibl || paths.output_ssgi_source);
	paths.share_primary_rays = plan.can_trace_sky && paths.use_software_gi;
	paths.trace_sky_irradiance = plan.can_trace_sky && (paths.use_diffuse_ibl || plan.preview_sky || paths.use_software_gi);
	paths.pair_primary_rays = paths.use_software_gi && paths.trace_software_specular &&
		(passes.ray_tracing.pair_gi_specular_primary_rays || passes.ray_tracing.pair_gi_specular_shadows);
	return paths;
}

}  // namespace render
