#include "../../source/render/source/lightingplan.hpp"

#include <cstdio>


int main()
{
	using namespace render;
	using View = EDebugRenderView;
	RenderPassSettings passes{};
	passes.gbuffer = true;
	passes.deferred_lighting = true;
	passes.global_illumination = true;
	passes.software_gi = true;
	passes.software_gi_sky_bounce = true;
	passes.software_gi_diffuse_bounces = 1;
	passes.software_gi_ssgi_fallback = true;
	passes.screen_space_global_illumination = true;
	passes.software_specular_reflections = true;
	passes.screen_space_reflections = true;
	passes.software_specular_ssr_fallback = true;
	passes.diffuse_ibl_sky_visibility = true;
	passes.ssgi_trace_method = ESsgiTraceMethod::kFidelityFxSssr;
	passes.ssr_trace_method = ESsgiTraceMethod::kFidelityFxSssr;
	passes.pair_gi_specular_shadows = true;

	LightingInputs inputs{ false, true, true, true, 1.0f, false };
	const auto plan = [&](View view) { return planLighting(passes, view, ELightingModel::kPBR, inputs); };
	const auto resolve = [&](View view) { return resolveLightingPaths(plan(view), passes, true, true); };
	const auto full = resolve(View::kFinal);
	if (!full.hybrid_diffuse || !full.hybrid_specular || !full.share_primary_rays || !full.pair_primary_rays ||
		!full.ssgi_hierarchy || !full.ssr_hierarchy || full.use_ssgi)
	{
		return 1;
	}
	const auto no_scene = resolveLightingPaths(plan(View::kFinal), passes, false, false);
	if (!no_scene.use_ssgi || !no_scene.trace_reflections || no_scene.trace_software_specular || no_scene.pair_primary_rays)
	{
		return 2;
	}
	const auto no_diffuse = resolveLightingPaths(plan(View::kFinal), passes, true, false);
	if (!no_diffuse.use_ssgi || !no_diffuse.trace_software_specular || no_diffuse.share_primary_rays || no_diffuse.pair_primary_rays)
	{
		return 3;
	}
	const auto raw = resolve(View::kSsgiRaw);
	const auto sky = resolve(View::kSoftwareGiSkyBounce);
	if (!raw.use_ssgi || raw.use_software_gi || !sky.use_software_gi || sky.output_ssgi_source || sky.trace_reflections)
	{
		return 4;
	}
	passes.software_gi_diffuse_bounces = 2;
	const auto multi = resolve(View::kFinal);
	if (multi.hybrid_diffuse || multi.ssgi_hierarchy || !multi.ssr_hierarchy)
	{
		return 5;
	}
	inputs.isolated_actor = true;
	const auto isolated = resolve(View::kFinal);
	if (isolated.trace_sky_irradiance || isolated.use_software_gi || isolated.trace_software_specular || !isolated.use_diffuse_ibl)
	{
		return 6;
	}
	inputs.isolated_actor = false;
	passes.screen_space_reflections = false;
	passes.software_specular_reflections = false;
	const auto hits = resolve(View::kScreenSpaceReflectionHits);
	if (!hits.ssr_hierarchy || hits.output_reflection_inputs || resolve(View::kFinal).trace_reflections)
	{
		return 7;
	}
#ifndef BOREAL_DEPLOY
	const auto sources = resolve(View::kReflectionSources);
	if (!sources.output_reflection_inputs || sources.trace_reflections || plan(View::kReflectionSources).view != View::kFinal)
	{
		return 8;
	}
#endif
	inputs.preview_sky = true;
	if (!resolve(View::kDirectOnly).trace_sky_irradiance)
	{
		return 9;
	}
	inputs.has_radiance = false;
	if (resolve(View::kDirectOnly).trace_sky_irradiance || !resolve(View::kDiffuseIblOnly).use_diffuse_ibl)
	{
		return 10;
	}
	passes.gbuffer = false;
	const auto disabled = resolve(View::kFinal);
	if (disabled.use_diffuse_ibl || disabled.use_software_gi || disabled.use_ssgi || disabled.trace_sky_irradiance)
	{
		return 11;
	}

	std::puts("PASS lighting plan");
	return 0;
}
