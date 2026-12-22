#pragma once

#include <engine/render/rendersettings.h>


namespace render {

struct LightingInputs
{
	bool isolated_actor;
	bool has_specular_brdf;
	bool has_radiance;
	bool has_irradiance;
	float diffuse_ibl_intensity;
	bool preview_sky;
};

// Decide what to prepare before allocating any ray tracing resources.
struct LightingPlan
{
	EDebugRenderView view;
	bool show_reflection_sources;
	bool show_software_specular;
	bool show_reflection_debug;
	bool show_reflection_color;
	bool show_reflections;
	bool show_ssgi_raw;
	bool show_gi_sky;
	bool show_indirect;
	bool isolate_lighting;
	bool use_indirect;
	bool software_requested;
	bool wants_software_gi;
	bool allow_ssgi;
	bool can_composite_reflections;
	bool wants_ssr;
	bool wants_software_specular;
	bool can_trace_sky;
	bool light_diffuse_ibl;
	bool show_diffuse_ibl;
	bool preview_sky;
};


inline LightingPlan planLighting(const RenderPassSettings& passes, EDebugRenderView output, ELightingModel model,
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
	plan.show_indirect = plan.show_ssgi_raw || plan.show_gi_sky || view == View::kIndirectOnly;
	plan.isolate_lighting = plan.show_indirect || view == View::kDirectOnly || view == View::kDiffuseIblOnly;

	const bool deferred = passes.direct.enabled && passes.geometry.gbuffer;
	const bool pbr = deferred && model == ELightingModel::kPBR;
	plan.use_indirect = deferred && passes.indirect_diffuse.enabled && (plan.show_indirect || view == View::kFinal || view == View::kLightingHDR);
	plan.software_requested = passes.indirect_diffuse.software_gi || plan.show_gi_sky;
	plan.wants_software_gi = plan.use_indirect && plan.software_requested && pbr && !inputs.isolated_actor && !plan.show_ssgi_raw;
	plan.allow_ssgi = plan.use_indirect && !plan.show_gi_sky && passes.indirect_diffuse.ssgi;

	plan.can_composite_reflections = pbr && view == View::kFinal && inputs.has_specular_brdf;
	plan.wants_ssr = plan.can_composite_reflections && passes.indirect_specular.ssr;
	plan.wants_software_specular = plan.can_composite_reflections && passes.indirect_specular.software_specular &&
		inputs.has_radiance && !inputs.isolated_actor;

	plan.can_trace_sky = pbr && passes.indirect_diffuse.sky_visibility && !inputs.isolated_actor && inputs.has_radiance;
	plan.light_diffuse_ibl = pbr && (inputs.has_irradiance || plan.can_trace_sky) && inputs.diffuse_ibl_intensity > 0.0f;
	plan.show_diffuse_ibl = view == View::kFinal || view == View::kLightingHDR || plan.show_reflection_color || view == View::kDiffuseIblOnly;
	plan.preview_sky = inputs.preview_sky;
	return plan;
}


// Scene preparation can succeed even when the diffuse pipeline is unavailable.
struct LightingPaths
{
	bool use_software_gi;
	bool trace_software_specular;
	bool output_reflection_inputs;
	bool trace_reflections;
	bool hybrid_specular;
	bool use_ssgi;
	bool hybrid_diffuse;
	bool output_ssgi_source;
	bool ssgi_hierarchy;
	bool ssr_hierarchy;
	bool use_diffuse_ibl;
	bool trace_sky_irradiance;
	bool share_primary_rays;
	bool pair_primary_rays;

	// Preserve independent software diffuse and sky paths on target allocation failure.
	void disableReflections()
	{
		output_reflection_inputs = false;
		trace_software_specular = false;
		trace_reflections = false;
		hybrid_specular = false;
		ssr_hierarchy = false;
		pair_primary_rays = false;
	}

	void disableScreenDiffuse()
	{
		output_ssgi_source = false;
		use_ssgi = false;
		hybrid_diffuse = false;
		ssgi_hierarchy = false;
	}
};


inline LightingPaths resolveLightingPaths(const LightingPlan& plan, const RenderPassSettings& passes,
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
	paths.hybrid_diffuse = paths.use_software_gi && passes.indirect_diffuse.ssgi_fallback &&
		passes.indirect_diffuse.bounces == 1 && passes.indirect_diffuse.sky_bounce && !plan.show_gi_sky;
	paths.output_ssgi_source = paths.use_ssgi || paths.hybrid_diffuse;
	paths.ssgi_hierarchy = paths.output_ssgi_source && passes.indirect_diffuse.ssgi_trace_method == ESsgiTraceMethod::kFidelityFxSssr;
	paths.ssr_hierarchy = paths.trace_reflections && passes.indirect_specular.ssr_trace_method == ESsgiTraceMethod::kFidelityFxSssr;

	paths.use_diffuse_ibl = plan.light_diffuse_ibl && (plan.show_diffuse_ibl || paths.output_ssgi_source);
	paths.share_primary_rays = plan.can_trace_sky && paths.use_software_gi;
	paths.trace_sky_irradiance = plan.can_trace_sky && (paths.use_diffuse_ibl || plan.preview_sky || paths.use_software_gi);
	paths.pair_primary_rays = paths.use_software_gi && paths.trace_software_specular &&
		(passes.ray_tracing.pair_gi_specular_primary_rays || passes.ray_tracing.pair_gi_specular_shadows);
	return paths;
}

}  // namespace render
