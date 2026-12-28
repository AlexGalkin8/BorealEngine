#include "../../source/render/source/passes/lighting/lightingplan.hpp"

#include <cstdio>


int main()
{
	using namespace render;
	using View = EDebugRenderView;
	RenderPassSettings passes{};
	passes.geometry.gbuffer = true;
	passes.direct.enabled = true;
	passes.indirect_diffuse.enabled = true;
	passes.indirect_diffuse.software_gi = true;
	passes.indirect_diffuse.sky_bounce = true;
	passes.indirect_diffuse.bounces = 1;
	passes.indirect_diffuse.ssgi_fallback = true;
	passes.indirect_diffuse.ssgi = true;
	passes.indirect_specular.software_specular = true;
	passes.indirect_specular.ssr = true;
	passes.indirect_specular.ssr_fallback = true;
	passes.indirect_diffuse.sky_visibility = true;
	passes.indirect_diffuse.ssgi_trace_method = ESsgiTraceMethod::kFidelityFxSssr;
	passes.indirect_specular.ssr_trace_method = ESsgiTraceMethod::kFidelityFxSssr;
	passes.ray_tracing.pair_gi_specular_shadows = true;

	LightingInputs inputs{ false, true, true, true, 1.0f, false };
	const auto plan = [&](View view) { return planLighting(passes, view, ELightingModel::kPBR, inputs); };
	const auto resolve = [&](View view) { return resolveLightingPaths(plan(view), passes, true, true); };
	const auto full = resolve(View::kFinal);
	if (!full.hybrid_diffuse || !full.hybrid_specular || !full.share_primary_rays || !full.pair_primary_rays ||
		!full.ssgi_hierarchy || !full.ssr_hierarchy || full.use_ssgi)
	{
		return 1;
	}
	passes.indirect_specular.ssr = false;
	passes.indirect_specular.software_specular = false;
	const auto without_reflections = resolve(View::kFinal);
	passes.indirect_specular.ssr = true;
	passes.indirect_specular.software_specular = true;
	if (without_reflections.output_reflection_inputs || without_reflections.trace_software_specular || without_reflections.trace_reflections ||
		without_reflections.hybrid_specular || without_reflections.ssr_hierarchy || without_reflections.pair_primary_rays ||
		!without_reflections.output_ssgi_source || !without_reflections.hybrid_diffuse || !without_reflections.share_primary_rays)
	{
		return 21;
	}
	auto without_source = full;
	without_source.disableScreenDiffuse();
	if (without_source.output_ssgi_source || without_source.use_ssgi || without_source.hybrid_diffuse || without_source.ssgi_hierarchy ||
		!without_source.use_software_gi || !without_source.output_reflection_inputs || !without_source.hybrid_specular)
	{
		return 22;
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
	const auto software_raw = resolve(View::kSoftwareGiRaw);
	if (!plan(View::kSoftwareGiRaw).show_indirect || !software_raw.use_software_gi || software_raw.use_ssgi ||
		!software_raw.hybrid_diffuse || software_raw.trace_software_specular)
	{
		return 41;
	}
	for (const auto view : { View::kDiffuseSkyRaw, View::kDiffuseSkyHdr })
	{
		const auto preview = resolve(view);
		if (!preview.trace_sky_irradiance || preview.use_software_gi || preview.output_ssgi_source ||
			!preview.screen_trace_sky || !full.screen_trace_sky || preview.ssgi_hierarchy != full.ssgi_hierarchy) return 42;
		passes.indirect_diffuse.ssgi_fallback = false;
		const auto world_only = resolve(view);
		passes.indirect_diffuse.ssgi_fallback = true;
		if (world_only.screen_trace_sky || world_only.ssgi_hierarchy || !world_only.trace_sky_irradiance) return 43;
	}
	const auto raw = resolve(View::kSsgiRaw);
	const auto sky = resolve(View::kSoftwareGiSkyBounce);
	if (!raw.use_ssgi || raw.use_software_gi || !sky.use_software_gi || sky.output_ssgi_source || sky.trace_reflections)
	{
		return 4;
	}
	passes.indirect_diffuse.bounces = 2;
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
	passes.indirect_specular.ssr = false;
	passes.indirect_specular.software_specular = false;
	const auto software_only = resolve(View::kFinal);
	if (software_only.output_ssgi_source || software_only.output_reflection_inputs || !software_only.use_software_gi)
	{
		return 23;
	}
	passes.indirect_diffuse.software_gi = false;
	const auto screen_only = resolve(View::kFinal);
	if (!screen_only.output_ssgi_source || screen_only.output_reflection_inputs)
	{
		return 24;
	}
	passes.indirect_diffuse.software_gi = true;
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
	passes.geometry.gbuffer = false;
	const auto disabled = resolve(View::kFinal);
	if (disabled.use_diffuse_ibl || disabled.use_software_gi || disabled.use_ssgi || disabled.trace_sky_irradiance)
	{
		return 11;
	}

	passes.postprocess.anti_aliasing.taa = true;
	passes.postprocess.anti_aliasing.fxaa = false;
	if (passes.isTaaActive(View::kFinal))
	{
		return 12;
	}
	passes.geometry.gbuffer = true;
	if (!passes.isTaaActive(View::kFinal) || passes.isTaaActive(View::kDirectOnly))
	{
		return 13;
	}
	passes.postprocess.anti_aliasing.fxaa = true;
	if (passes.isTaaActive(View::kFinal))
	{
		return 14;
	}
	passes.postprocess.anti_aliasing.fxaa = false;
	passes.postprocess.enabled = false;
	if (passes.isTaaActive(View::kFinal))
	{
		return 15;
	}

	render::PostprocessSettings post;
	if (!post.isFxaaActive() || post.isAutoExposureActive())
	{
		return 16;
	}
	post.exposure.automatic = true;
	if (!post.isAutoExposureActive())
	{
		return 17;
	}
	post.exposure.enabled = false;
	if (post.isAutoExposureActive() || !post.isFxaaActive())
	{
		return 18;
	}
	post.exposure.enabled = true;
	post.tone_mapping.enabled = false;
	if (post.isAutoExposureActive() || post.isFxaaActive())
	{
		return 19;
	}
	post.tone_mapping.enabled = true;
	post.enabled = false;
	if (post.isAutoExposureActive() || post.isFxaaActive())
	{
		return 20;
	}

	std::puts("PASS lighting plan");
	return 0;
}
