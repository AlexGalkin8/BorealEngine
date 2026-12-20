#pragma once

#include <engine/render/renderer.h>

namespace engine {

enum class ELightingQuality { kLow, kMedium, kHigh, kCustom };

struct LightingQualityScope
{
	render::ERenderPass pass;
	render::EAmbientOcclusion ao;
	bool all = false;
};

// Apply and detect presets from the same fields. Never change the selected lighting method or scene authoring.
template<typename Settings, typename Visit>
void visitLightingQuality(Settings& settings, LightingQualityScope scope, ELightingQuality quality, Visit visit)
{
	using Pass = render::ERenderPass;
	using Resolution = render::ESoftwareGiPixelResolution;
	const bool low = quality == ELightingQuality::kLow;
	const bool high = quality == ELightingQuality::kHigh;
	const auto includes = [&](Pass pass) { return scope.all || scope.pass == pass; };
	const Resolution resolution = low ? Resolution::kHalf : high ? Resolution::kFull : Resolution::kAdaptive;

	if (includes(Pass::kGlobalIllumination))
	{
		if (settings.software_gi)
		{
			visit(settings.software_gi_pixel_resolution, resolution);
			visit(settings.software_gi_rays_per_pixel, 1u);
			visit(settings.software_gi_diffuse_bounces, 1u);
		}
		else if (settings.screen_space_global_illumination)
		{
			visit(settings.ssgi_ray_count, low ? 4u : high ? 16u : 8u);
		}
	}
	if (includes(Pass::kSoftwareSpecular))
	{
		visit(settings.software_specular_resolution, resolution);
	}
	if (includes(Pass::kSsr) && settings.ssr_trace_method == render::ESsgiTraceMethod::kLinear)
	{
		visit(settings.ssr_step_count, low ? 32u : high ? 128u : 64u);
	}
	if (includes(Pass::kSsao))
	{
		if (scope.ao == render::EAmbientOcclusion::kXeGtao)
		{
			visit(settings.xegtao_quality, low ? 0u : high ? 2u : 1u);
		}
		else
		{
			visit(settings.ssao_sample_count, low ? 8u : high ? 32u : 16u);
		}
	}
	if (includes(Pass::kPointShadows))
	{
		visit(settings.point_shadow_filtering, !low);
		if (!low)
		{
			visit(settings.point_shadow_pcss, high);
		}
	}
}


inline ELightingQuality getLightingQuality(const render::RenderPassSettings& settings, LightingQualityScope scope)
{
	for (auto quality : { ELightingQuality::kLow, ELightingQuality::kMedium, ELightingQuality::kHigh })
	{
		bool found = false;
		bool matches = true;
		visitLightingQuality(settings, scope, quality, [&](auto value, auto expected)
		{
			found = true;
			matches &= value == expected;
		});
		if (found && matches)
		{
			return quality;
		}
	}
	return ELightingQuality::kCustom;
}


inline void applyLightingQuality(render::RenderPassSettings& settings, LightingQualityScope scope, ELightingQuality quality)
{
	if (quality != ELightingQuality::kCustom)
	{
		visitLightingQuality(settings, scope, quality, [](auto& value, auto target) { value = target; });
	}
}

}  // namespace engine
