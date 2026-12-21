#include "../../source/engine/source/renderquality.hpp"

#ifndef BOREAL_DEPLOY
#include "../../source/engine/source/debug/passcontrols.hpp"
#endif

#include <cstdio>


int main()
{
	using namespace engine;
	using Quality = ERenderQuality;
	using Pass = render::ERenderPass;
	using Ao = render::EAmbientOcclusion;
	using Limit = render::EDirectionalFilterLimit;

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
				if (settings.geometry.lod_error_pixels != (low ? 4.0f : high ? 1.0f : 2.0f) ||
					settings.postprocess.anti_aliasing.fxaa_search_steps != (low ? 4u : high ? 8u : 6u) ||
					settings.shadows.directional_filter_limit != (low ? Limit::kHard : high ? Limit::kScene : Limit::kPcf))
				{
					return 2;
				}
				const auto other = low ? Quality::kHigh : Quality::kLow;
				applyRenderQuality(settings, { Pass::kGBuffer, ao }, other);
				if (getRenderQuality(settings, { Pass::kDepthPrepass, ao }) != other || getRenderQuality(settings, all) != Quality::kCustom ||
					getRenderQuality(settings, { Pass::kDirectionalShadows, ao }) != quality)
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
	saved.remember(Pass::kDepthPrepass, Quality::kMedium);
	saved.remember(Pass::kPostprocess, Quality::kHigh);
	render::RenderPassSettings restored;
	saved.restore(restored, Ao::kXeGtao);
	if (restored.geometry.lod_error_pixels != 2.0f || restored.postprocess.anti_aliasing.fxaa_search_steps != 8 ||
		restored.indirect_diffuse.resolution != render::ESoftwareGiPixelResolution::kHalf)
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
