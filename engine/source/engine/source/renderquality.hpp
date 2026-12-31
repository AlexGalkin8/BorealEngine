#pragma once

#include <engine/render/rendersettings.h>
#include <engine/render/renderpassstatus.h>
#include <string_view>

namespace engine {

enum class ERenderQuality { kLow, kMedium, kHigh, kCustom };

struct RenderQualityScope
{
	render::ERenderPass pass;
	render::EAmbientOcclusion ao;
	bool all = false;
};

// Global Low retains PCF to avoid losing receivers at shadow edges.
// Directional Shadows keeps a separate Hard choice for an individual pass.
constexpr ERenderQuality getPassQuality(render::ERenderPass pass, ERenderQuality quality, bool all)
{
	if (all && pass == render::ERenderPass::kDirectionalShadows && quality == ERenderQuality::kLow)
	{
		return ERenderQuality::kMedium;
	}
	return quality;
}


// Apply and detect presets from the same fields. Never change the selected lighting method or scene authoring.
template<typename Settings, typename Visit>
void visitRenderQuality(Settings& settings, RenderQualityScope scope, ERenderQuality quality, Visit visit)
{
	using Pass = render::ERenderPass;
	using Resolution = render::ESoftwareGiPixelResolution;
	const bool low = quality == ERenderQuality::kLow;
	const bool high = quality == ERenderQuality::kHigh;
	const auto includes = [&](Pass pass) { return scope.all || scope.pass == pass; };
	const Resolution resolution = low ? Resolution::kQuarter : high ? Resolution::kFull : Resolution::kHalf;

	if (includes(Pass::kGBuffer) || includes(Pass::kDepthPrepass))
	{
		visit(settings.geometry.lod_error_pixels, low ? 4.0f : high ? 1.0f : 2.0f);
	}
	if (includes(Pass::kDirectionalShadows))
	{
		using Limit = render::EDirectionalFilterLimit;
		const auto sun = getPassQuality(Pass::kDirectionalShadows, quality, scope.all);
		const auto limit = sun == ERenderQuality::kLow ? Limit::kHard : sun == ERenderQuality::kHigh ? Limit::kScene : Limit::kPcf;
		visit(settings.shadows.directional_filter_limit, limit);
	}
	if (includes(Pass::kPostprocess) || includes(Pass::kFxaa))
	{
		visit(settings.postprocess.anti_aliasing.fxaa_search_steps, low ? 4u : high ? 8u : 6u);
	}
	if (includes(Pass::kGlobalIllumination))
	{
		if (settings.indirect_diffuse.software_gi)
		{
			visit(settings.indirect_diffuse.resolution, resolution);
			visit(settings.indirect_diffuse.rays_per_pixel, 1u);
			// Screen reuse needs one hit. Keep continuation settings intact when there is no second hit.
			const bool two_hits = !settings.indirect_diffuse.requestsScreenReuse();
			visit(settings.indirect_diffuse.bounces, two_hits ? 2u : 1u);
			if (two_hits && settings.indirect_diffuse.enabled)
			{
				visit(settings.indirect_diffuse.brdf_bounces, true);
				visit(settings.ray_tracing.compaction, render::ERayCompactionMode::kAnyHitAndBounces);
			}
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


inline ERenderQuality getRenderQuality(const render::RenderPassSettings& settings, RenderQualityScope scope)
{
	for (auto quality : { ERenderQuality::kLow, ERenderQuality::kMedium, ERenderQuality::kHigh })
	{
		bool found = false;
		bool matches = true;
		visitRenderQuality(settings, scope, quality, [&](auto value, auto expected)
		{
			found = true;
			matches &= value == expected;
		});
		if (found && matches)
		{
			return quality;
		}
	}
	return ERenderQuality::kCustom;
}


inline void applyRenderQuality(render::RenderPassSettings& settings, RenderQualityScope scope, ERenderQuality quality)
{
	if (quality != ERenderQuality::kCustom)
	{
		visitRenderQuality(settings, scope, quality, [](auto& value, auto target) { value = target; });
	}
}

// Store explicit selections only. A missing entry leaves project settings untouched.
struct RenderQualityPreferences
{
	using Pass = render::ERenderPass;
	using Quality = ERenderQuality;

	struct Entry
	{
		Pass pass;
		const char* key;
		Quality quality = Quality::kCustom;
	};

	Entry entries[8] = {
		{ Pass::kGBuffer, "Geometry" },
		{ Pass::kDirectionalShadows, "DirectionalShadows" },
		{ Pass::kPointShadows, "PointShadows" },
		{ Pass::kSsao, "AmbientOcclusion" },
		{ Pass::kGlobalIllumination, "IndirectDiffuse" },
		{ Pass::kSsr, "SSR" },
		{ Pass::kSoftwareSpecular, "IndirectSpecular" },
		{ Pass::kFxaa, "FXAA" }
	};

	static constexpr const char* kLabels[] = { "Low", "Medium", "High", "Custom" };

	void read(std::string_view line)
	{
		const auto separator = line.find('=');
		if (separator == std::string_view::npos)
		{
			return;
		}
		for (auto& entry : entries)
		{
			if (line.substr(0, separator) == entry.key)
			{
				for (auto quality : { Quality::kLow, Quality::kMedium, Quality::kHigh })
				{
					if (line.substr(separator + 1) == kLabels[static_cast<size_t>(quality)])
					{
						entry.quality = quality;
					}
				}
				return;
			}
		}
	}

	void remember(Pass pass, Quality quality, bool all = false)
	{
		if (pass == Pass::kDepthPrepass)
		{
			pass = Pass::kGBuffer;
		}
		if (pass == Pass::kPostprocess)
		{
			pass = Pass::kFxaa;
		}
		for (auto& entry : entries)
		{
			if (all || entry.pass == pass)
			{
				entry.quality = getPassQuality(entry.pass, quality, all);
			}
		}
	}

	void restore(render::RenderPassSettings& settings, render::EAmbientOcclusion ao) const
	{
		for (const auto& entry : entries)
		{
			applyRenderQuality(settings, { entry.pass, ao }, entry.quality);
		}
	}

	// Editing one budget in Advanced must not clear other saved presets.
	bool discardOverrides(const render::RenderPassSettings& settings, render::EAmbientOcclusion ao)
	{
		bool changed = false;
		for (auto& entry : entries)
		{
			if (entry.quality == Quality::kCustom)
			{
				continue;
			}
			// A temporarily inactive method has no applicable fields. Keep its saved budget.
			visitRenderQuality(settings, { entry.pass, ao }, entry.quality, [&](auto value, auto expected)
			{
				if (value != expected)
				{
					entry.quality = Quality::kCustom;
					changed = true;
				}
			});
		}
		return changed;
	}
};

}  // namespace engine
