#pragma once

#include <engine/render/rendersettings.h>
#include <engine/render/renderpassstatus.h>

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
		if (settings.indirect_diffuse.software_gi)
		{
			visit(settings.indirect_diffuse.resolution, resolution);
			visit(settings.indirect_diffuse.rays_per_pixel, 1u);
			visit(settings.indirect_diffuse.bounces, 1u);
		}
		else if (settings.indirect_diffuse.ssgi)
		{
			visit(settings.indirect_diffuse.ssgi_ray_count, low ? 4u : high ? 16u : 8u);
		}
	}
	if (includes(Pass::kSoftwareSpecular))
	{
		visit(settings.indirect_specular.resolution, resolution);
	}
	if (includes(Pass::kSsr) && settings.indirect_specular.ssr_trace_method == render::ESsgiTraceMethod::kLinear)
	{
		visit(settings.indirect_specular.ssr_step_count, low ? 32u : high ? 128u : 64u);
	}
	if (includes(Pass::kSsao))
	{
		if (scope.ao == render::EAmbientOcclusion::kXeGtao)
		{
			visit(settings.ambient_occlusion.xegtao_quality, low ? 0u : high ? 2u : 1u);
		}
		else
		{
			visit(settings.ambient_occlusion.ssao_sample_count, low ? 8u : high ? 32u : 16u);
		}
	}
	if (includes(Pass::kPointShadows))
	{
		visit(settings.shadows.point_filtering, !low);
		if (!low)
		{
			visit(settings.shadows.point_pcss, high);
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
