#include "../../source/engine/source/renderquality.hpp"

#ifndef BOREAL_DEPLOY
#include "../../source/engine/source/debug/passcontrols.hpp"
#include "../../source/engine/source/debug/renderoptions.hpp"
#endif

#include <cstdio>


namespace {

constexpr bool checkGiReblurRadii()
{
	using Resolution = render::ESoftwareGiPixelResolution;
	render::DenoisingSettings settings{};
	const auto original = settings.gi_reblur;
	for (auto mode : { Resolution::kFull, Resolution::k1080p, Resolution::kAdaptive, Resolution::kAdaptive4x4 })
	{
		if (settings.getGiReblurTuning(mode) != original) return false;
	}

	for (auto mode : { Resolution::kHalf, Resolution::kQuarter })
	{
		const float divisor = mode == Resolution::kHalf ? 2.f : 4.f;
		auto expected = original;
		expected.prepass_radius /= divisor;
		expected.max_radius /= divisor;
		if (settings.getGiReblurTuning(mode) != expected || settings.gi_reblur != original) return false;
	}

	settings.gi_reblur.prepass_radius = 0.f;
	settings.gi_reblur.min_radius = 1.f;
	settings.gi_reblur.max_radius = 2.f;
	const auto custom = settings.getGiReblurTuning(Resolution::kQuarter);
	return custom.prepass_radius == 0.f && custom.min_radius == 0.5f && custom.max_radius == 0.5f;
}

static_assert(checkGiReblurRadii());
static_assert(render::isValidSsrStepCount(0) && !render::isValidSsrStepCount(1));
static_assert(render::isValidSsrStepCount(16) && render::isValidSsrStepCount(256) && !render::isValidSsrStepCount(257));


bool checkBounceQuality()
{
	using namespace engine;
	using Quality = ERenderQuality;
	using Pass = render::ERenderPass;
	using Compaction = render::ERayCompactionMode;
	const RenderQualityScope gi{ Pass::kGlobalIllumination, render::EAmbientOcclusion::kXeGtao };
	const RenderQualityScope all{ gi.pass, gi.ao, true };
	render::RenderPassSettings settings{};
	auto& diffuse = settings.indirect_diffuse;
	auto& compaction = settings.ray_tracing.compaction;
	applyRenderQuality(settings, all, Quality::kHigh);
	if (diffuse.bounces != 2 || !diffuse.usesBrdfBounces() || compaction != Compaction::kAnyHitAndBounces) return false;

	RenderQualityPreferences saved;
	saved.remember(gi.pass, Quality::kHigh, true);
	compaction = Compaction::kDisabled;
	if (getRenderQuality(settings, gi) != Quality::kCustom || getRenderQuality(settings, all) != Quality::kCustom) return false;
	if (!saved.discardOverrides(settings, gi.ao)) return false;
	saved.restore(settings, gi.ao);
	if (compaction != Compaction::kDisabled || getRenderQuality(settings, { Pass::kSoftwareSpecular, gi.ao }) != Quality::kHigh) return false;

	saved.read("IndirectDiffuse=High");
	saved.restore(settings, gi.ao);
	if (getRenderQuality(settings, all) != Quality::kHigh || compaction != Compaction::kAnyHitAndBounces) return false;
	diffuse.brdf_bounces = false;
	if (getRenderQuality(settings, all) != Quality::kCustom || !saved.discardOverrides(settings, gi.ao)) return false;

	for (auto quality : { Quality::kLow, Quality::kMedium, Quality::kHigh })
	{
		// Hybrid GI retains screen hits. Inactive continuation controls survive a preset change.
		diffuse.ssgi_fallback = true;
		diffuse.sky_bounce = true;
		diffuse.brdf_bounces = false;
		compaction = Compaction::kDisabled;
		applyRenderQuality(settings, gi, quality);
		if (!diffuse.usesScreenReuse() || diffuse.brdf_bounces || compaction != Compaction::kDisabled ||
			getRenderQuality(settings, gi) != quality) return false;

		// An inactive hybrid request must not cap a regular path at one hit.
		diffuse.sky_bounce = false;
		applyRenderQuality(settings, gi, quality);
		if (diffuse.bounces != 2 || !diffuse.ssgi_fallback || diffuse.sky_bounce || diffuse.usesScreenReuse() ||
			!diffuse.usesBrdfBounces() || getRenderQuality(settings, gi) != quality) return false;

		diffuse.sky_bounce = true;
		diffuse.ssgi_fallback = false;
		diffuse.brdf_bounces = false;
		diffuse.enabled = false;
		compaction = Compaction::kAnyHit;
		applyRenderQuality(settings, gi, quality);
		if (diffuse.enabled || diffuse.brdf_bounces || compaction != Compaction::kAnyHit) return false;

		diffuse.enabled = true;
		applyRenderQuality(settings, gi, quality);
		if (diffuse.bounces != 2 || !diffuse.usesBrdfBounces() || compaction != Compaction::kAnyHitAndBounces ||
			getRenderQuality(settings, gi) != quality) return false;
	}
	diffuse.software_gi = false;
	compaction = Compaction::kAnyHit;
	applyRenderQuality(settings, all, Quality::kHigh);
	return compaction == Compaction::kAnyHit && diffuse.bounces == 2 && !diffuse.usesBrdfBounces();
}

#ifndef BOREAL_DEPLOY
bool checkLightingModes()
{
	using namespace engine;
	using Reflection = render::EReflectionMethod;
	static_assert(render::getReflectionMethod(false, false, true) == Reflection::kNone);
	static_assert(render::getReflectionMethod(false, true, true) == Reflection::kSoftware);
	static_assert(render::getReflectionMethod(true, false, true) == Reflection::kSsr);
	static_assert(render::getReflectionMethod(true, true, false) == Reflection::kSeparate);
	static_assert(render::getReflectionMethod(true, true, true) == Reflection::kHybrid);
	render::IndirectSpecularSettings specular;
	for (auto mode : { Reflection::kSeparate, Reflection::kSsr, Reflection::kNone, Reflection::kSoftware, Reflection::kHybrid })
	{
		selectReflectionMethod(specular, mode);
		if (getConfiguredReflectionMethod(specular) != mode || specular.ssr_fallback != (mode == Reflection::kHybrid)) return false;
	}
	selectReflectionMethod(specular, Reflection::kSsr);
	if (!specular.ssr_fallback) return false;

	render::RenderPassSettings settings{};
	auto& diffuse = settings.indirect_diffuse;
	diffuse.bounces = 3;
	diffuse.sky_bounce = false;
	diffuse.brdf_bounces = true;
	diffuse.reproject_hits = true;
	for (auto method : { GiMethod::kNone, GiMethod::kSsgi, GiMethod::kSoftwarePixels, GiMethod::kSsgiWithSoftwareGi })
	{
		selectGiMethod(diffuse, method);
		const bool hybrid = method == GiMethod::kSsgiWithSoftwareGi;
		if (getConfiguredGiMethod(settings) != method || diffuse.usesScreenReuse() != hybrid ||
			diffuse.bounces != (hybrid ? 1u : 3u) || diffuse.sky_bounce != hybrid || !diffuse.brdf_bounces ||
			!diffuse.reproject_hits || diffuse.ssgi != (method != GiMethod::kNone)) return false;
	}
	return true;
}


bool checkTraceOptions()
{
	using namespace engine;
	using Resolution = render::ESoftwareGiPixelResolution;
	render::RenderSettings project{};
	project.passes.indirect_specular.resolution = Resolution::kHalf;
	const RenderOptions invalid{ { "indirect_specular.resolution", "0" }, { "indirect_diffuse.resolution", "0" },
		{ "indirect_diffuse.sky_trace_distance", "9000" }, { "ray_tracing.pair_gi_specular_shadows", "1" } };
	const auto restored = restoreRenderOptions(project, invalid, {}).passes;
	if (restored.indirect_diffuse.resolution != Resolution::k1080p ||
		restored.indirect_diffuse.sky_trace_distance != project.passes.indirect_diffuse.sky_trace_distance ||
		!restored.ray_tracing.pair_gi_specular_shadows || restored.ray_tracing.pair_gi_specular_primary_rays) return false;
	for (const auto width : { 1280u, 1920u })
	{
		const auto height = width * 9 / 16;
		const auto size = render::getSoftwareGiPixelTraceSize(width, height, restored.indirect_specular.resolution);
		if (size[0] != width / 2 || size[1] != height / 2) return false;
	}
	for (const auto mode : { Resolution::kFull, Resolution::kHalf, Resolution::kQuarter, Resolution::kAdaptive, Resolution::kAdaptive4x4 })
	{
		auto current = project;
		current.passes.indirect_specular.resolution = mode;
		current.passes.indirect_diffuse.sky_trace_distance = render::kMaxSkyTraceDistance;
		RenderOptions options;
		rememberRenderOptions(options, current, project);
		const auto loaded = restoreRenderOptions(project, options, {}).passes;
		if (loaded.indirect_specular.resolution != mode || loaded.indirect_diffuse.sky_trace_distance != render::kMaxSkyTraceDistance) return false;
	}
	return true;
}


bool checkSavedRenderQuality()
{
	using namespace engine;
	using Quality = ERenderQuality;
	using Pass = render::ERenderPass;
	using Resolution = render::ESoftwareGiPixelResolution;
	const render::RenderSettings project{};
	const RenderQualityScope scope{ Pass::kGlobalIllumination, project.ambient_occlusion, true };
	auto selected = project;
	RenderOptions options;
	for (auto quality : { Quality::kHigh, Quality::kLow, Quality::kMedium })
	{
		auto previous = selected;
		applyRenderQuality(selected.passes, scope, quality);
		rememberRenderOptions(options, selected, previous);
		RenderQualityPreferences saved;
		saved.remember(scope.pass, quality, true);
		RenderQualityPreferences reopened;
		for (const auto& entry : saved.entries)
		{
			reopened.read(std::format("{}={}", entry.key, saved.kLabels[static_cast<size_t>(entry.quality)]));
		}
		const auto restored = restoreRenderOptions(project, options, reopened);
		if (getRenderQuality(restored.passes, scope) != quality || reopened.discardOverrides(restored.passes, scope.ao)) return false;
	}
	// Explicit values in an older layout still take precedence over a named preset.
	RenderQualityPreferences legacy;
	legacy.read("IndirectDiffuse=Medium");
	options["indirect_diffuse.resolution"] = std::to_string(static_cast<int>(Resolution::kAdaptive));
	options["indirect_diffuse.bounces"] = "1";
	const auto restored = restoreRenderOptions(project, options, legacy);
	const auto& diffuse = restored.passes.indirect_diffuse;
	return diffuse.resolution == Resolution::kAdaptive && diffuse.bounces == 1 && legacy.discardOverrides(restored.passes, scope.ao);
}


bool checkRenderOptionRestore()
{
	using namespace engine;
	using Pass = render::ERenderPass;
	using Quality = ERenderQuality;
	using Ao = render::EAmbientOcclusion;
	using Trace = render::ESsgiTraceMethod;
	using Resolution = render::ESoftwareGiPixelResolution;
	render::RenderSettings project{};
	project.passes.indirect_diffuse.bounces = 3;
	project.passes.indirect_diffuse.resolution = Resolution::kQuarter;
	project.passes.indirect_specular.ssr_step_count = 96;
	project.passes.ambient_occlusion.xegtao_quality = 2;
	project.passes.postprocess.exposure.ev = -1.5f;

	// Save just a method switch. An older layout may have no individual budgets.
	auto current = project;
	current.ambient_occlusion = Ao::kCompute;
	selectGiMethod(current.passes.indirect_diffuse, GiMethod::kSsgi);
	current.passes.indirect_specular.ssr_trace_method = Trace::kFidelityFxSssr;
	current.passes.postprocess.exposure.ev = 1.0f;
	RenderOptions options;
	if (!rememberRenderOptions(options, current, project) || rememberRenderOptions(options, current, current)) return false;
	RenderQualityPreferences presets;
	presets.remember(Pass::kGlobalIllumination, Quality::kLow, true);
	const auto restored = restoreRenderOptions(project, options, presets);
	const auto& passes = restored.passes;
	if (getConfiguredGiMethod(passes) != GiMethod::kSsgi || passes.indirect_diffuse.ssgi_ray_count != 4 ||
		passes.indirect_diffuse.bounces != 3 || passes.indirect_diffuse.resolution != Resolution::kQuarter ||
		passes.indirect_specular.ssr_step_count != 96 || restored.ambient_occlusion != Ao::kCompute ||
		passes.ambient_occlusion.ssao_sample_count != 8 || passes.ambient_occlusion.xegtao_quality != 2 ||
		passes.postprocess.exposure.ev != -1.5f) return false;

	// A stored hybrid request with incompatible controls remains editable. Loading must not change its bounce count.
	current = project;
	current.passes.indirect_diffuse.ssgi_fallback = true;
	current.passes.indirect_diffuse.bounces = 4;
	current.passes.indirect_diffuse.ssgi_trace_method = Trace::kFidelityFxSssr;
	current.passes.indirect_diffuse.ssgi_max_trace_distance = 15.0f;
	current.passes.indirect_specular.ssr_fallback = false;
	options.clear();
	rememberRenderOptions(options, current, project);
	const auto custom = restoreRenderOptions(project, options, presets);
	const auto& diffuse = custom.passes.indirect_diffuse;
	if (!diffuse.ssgi_fallback || diffuse.usesScreenReuse() || diffuse.bounces != 4 || diffuse.ssgi_max_trace_distance != 15.f ||
		custom.passes.indirect_specular.ssr_fallback || !presets.discardOverrides(custom.passes, custom.ambient_occlusion)) return false;
	options["indirect_diffuse.ssgi_trace_method"] = "0";
	options["indirect_diffuse.resolution"] = "3";
	options["indirect_specular.ssr_step_count"] = "7";
	const auto checked = restoreRenderOptions(project, options, presets);
	return checked.passes.indirect_diffuse.ssgi_max_trace_distance == render::kMaxSsgiTraceDistance &&
		checked.passes.indirect_diffuse.resolution == Resolution::kQuarter && checked.passes.indirect_specular.ssr_step_count == 32;
}
#endif

}  // namespace


int main()
{
	using namespace engine;
	using Quality = ERenderQuality;
	using Pass = render::ERenderPass;
	using Ao = render::EAmbientOcclusion;
	using Limit = render::EDirectionalFilterLimit;
	using Resolution = render::ESoftwareGiPixelResolution;

	if (!checkBounceQuality()) return 14;
#ifndef BOREAL_DEPLOY
	if (!checkLightingModes()) return 15;
	if (!checkRenderOptionRestore()) return 16;
	if (!checkTraceOptions()) return 17;
	if (!checkSavedRenderQuality()) return 21;
#endif

	for (auto ao : { Ao::kRaster, Ao::kCompute, Ao::kXeGtao })
	{
		for (bool software : { false, true })
		{
			for (auto quality : { Quality::kLow, Quality::kMedium, Quality::kHigh })
			{
				render::RenderPassSettings settings{};
				settings.indirect_diffuse.software_gi = software;
				settings.postprocess.exposure.ev = -1.5f;
				settings.postprocess.anti_aliasing.taa = true;
				settings.postprocess.anti_aliasing.fxaa = false;
				settings.shadows.directional = false;
				const RenderQualityScope all{ Pass::kGlobalIllumination, ao, true };
				applyRenderQuality(settings, all, quality);
				if (getRenderQuality(settings, all) != quality || settings.indirect_diffuse.software_gi != software ||
					settings.postprocess.exposure.ev != -1.5f || !settings.postprocess.anti_aliasing.taa ||
					settings.postprocess.anti_aliasing.fxaa || settings.shadows.directional)
				{
					return 1;
				}
				const bool low = quality == Quality::kLow;
				const bool high = quality == Quality::kHigh;
				const auto grid = low ? Resolution::kQuarter : high ? Resolution::kFull : Resolution::kHalf;
				if (settings.indirect_specular.resolution != grid || (software && settings.indirect_diffuse.resolution != grid) ||
					settings.geometry.lod_error_pixels != (low ? 4.0f : high ? 1.0f : 2.0f) ||
					settings.postprocess.anti_aliasing.fxaa_search_steps != (low ? 4u : high ? 8u : 6u) ||
					settings.shadows.directional_filter_limit != (high ? Limit::kScene : Limit::kPcf))
				{
					return 2;
				}
				const auto other = low ? Quality::kHigh : Quality::kLow;
				applyRenderQuality(settings, { Pass::kGBuffer, ao }, other);
				if (getRenderQuality(settings, { Pass::kDepthPrepass, ao }) != other || getRenderQuality(settings, all) != Quality::kCustom ||
					getRenderQuality(settings, { Pass::kDirectionalShadows, ao }) != (high ? Quality::kHigh : Quality::kMedium))
				{
					return 3;
				}
				applyRenderQuality(settings, { Pass::kDepthPrepass, ao }, quality);
				if (getRenderQuality(settings, all) != quality)
				{
					return 4;
				}
				applyRenderQuality(settings, { Pass::kFxaa, ao }, other);
				if (getRenderQuality(settings, { Pass::kPostprocess, ao }) != other ||
					getRenderQuality(settings, { Pass::kGBuffer, ao }) != quality)
				{
					return 5;
				}
			}
		}
	}
	RenderQualityPreferences saved;
	saved.remember(Pass::kGlobalIllumination, Quality::kLow, true);
	render::RenderPassSettings global_low{};
	const RenderQualityScope global{ Pass::kGlobalIllumination, Ao::kXeGtao, true };
	const RenderQualityScope sun{ Pass::kDirectionalShadows, global.ao };
	saved.restore(global_low, global.ao);
	if (getRenderQuality(global_low, global) != Quality::kLow || saved.discardOverrides(global_low, global.ao)) return 18;
	applyRenderQuality(global_low, sun, Quality::kLow);
	if (global_low.shadows.directional_filter_limit != Limit::kHard || getRenderQuality(global_low, global) != Quality::kCustom ||
		getRenderQuality(global_low, sun) != Quality::kLow) return 19;
	saved.read("DirectionalShadows=Low");
	saved.restore(global_low, global.ao);
	if (global_low.shadows.directional_filter_limit != Limit::kHard || saved.discardOverrides(global_low, global.ao)) return 20;

	saved.remember(Pass::kDepthPrepass, Quality::kMedium);
	saved.remember(Pass::kPostprocess, Quality::kHigh);
	render::RenderPassSettings restored;
	saved.restore(restored, Ao::kXeGtao);
	if (restored.geometry.lod_error_pixels != 2.0f || restored.postprocess.anti_aliasing.fxaa_search_steps != 8 ||
		restored.indirect_diffuse.resolution != Resolution::kQuarter)
	{
		return 6;
	}
	restored.geometry.lod_error_pixels = 1.5f;
	if (!saved.discardOverrides(restored, Ao::kXeGtao) || saved.discardOverrides(restored, Ao::kXeGtao))
	{
		return 7;
	}
	restored.indirect_specular.ssr_trace_method = render::ESsgiTraceMethod::kFidelityFxSssr;
	if (saved.discardOverrides(restored, Ao::kXeGtao))
	{
		return 12;
	}
	saved.read("FXAA=Medium");
	saved.read("Geometry=Invalid");
	saved.read("FXAA=Unknown");
	saved.restore(restored, Ao::kXeGtao);
	if (restored.geometry.lod_error_pixels != 1.5f || restored.postprocess.anti_aliasing.fxaa_search_steps != 6)
	{
		return 8;
	}
#ifndef BOREAL_DEPLOY
	for (const auto& controls : kPasses)
	{
		if (!controls.enabled)
		{
			continue;
		}
		render::RenderPassSettings defaults;
		auto modified = defaults;
		controls.enabled(modified) = !controls.enabled(defaults);
		resetRenderPass(modified, controls.pass, -1.5f);
		if (controls.enabled(modified) != controls.enabled(defaults))
		{
			return 9;
		}
	}
	restored.indirect_diffuse.sky_visibility = false;
	restored.ray_tracing.sun_csm = false;
	resetRenderPass(restored, Pass::kGlobalIllumination, 1.0f);
	if (restored.indirect_diffuse.sky_visibility || restored.ray_tracing.sun_csm ||
		restored.indirect_diffuse.resolution != render::ESoftwareGiPixelResolution::kFull)
	{
		return 10;
	}
	restored.postprocess.anti_aliasing.taa = true;
	resetRenderPass(restored, Pass::kFxaa, -1.5f);
	restored.postprocess.exposure.automatic = true;
	restored.postprocess.exposure.brighten_rate = 0.0f;
	restored.postprocess.tone_mapping.enabled = false;
	resetRenderPass(restored, Pass::kExposure, -1.5f);
	if (restored.postprocess.anti_aliasing.taa || !restored.postprocess.anti_aliasing.fxaa || restored.postprocess.exposure.ev != -1.5f)
	{
		return 11;
	}
	if (restored.postprocess.exposure.automatic || restored.postprocess.exposure.brighten_rate != render::kDefaultExposureBrightenRate ||
		restored.postprocess.tone_mapping.enabled)
	{
		return 12;
	}
	resetRenderPass(restored, Pass::kToneMapping, 0.0f);
	if (!restored.postprocess.isFxaaActive() || restored.postprocess.exposure.ev != -1.5f)
	{
		return 13;
	}
#endif
	std::puts("PASS render quality");
	return 0;
}
