#include "passsettings.hpp"
#include "graphinspection.hpp"
#include "passcontrols.hpp"
#include "passprofile.hpp"
#include "raytracing.hpp"
#include "widgets.hpp"
#include <engine/scene/scene.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cstdio>
#include <span>


namespace engine {

void drawSkyIntensity(scene::Scene& scene)
{
	float intensity = scene.getDiffuseIblIntensity();
	if (ImGui::SliderFloat("Sky Intensity", &intensity, 0.0f, scene::kMaxDiffuseIblIntensity,
		"%.2f", ImGuiSliderFlags_AlwaysClamp))
	{
		scene.setDiffuseIblIntensity(intensity);
	}
	ImGui::SetItemTooltip("Scales diffuse sky before RELAX and sky lighting at GI hits. Does not change the background.");
}


static bool frameSlider(const char* label, uint32_t& value, uint32_t low, uint32_t high, const char* hint)
{
	const bool changed = ImGui::SliderScalar(label, ImGuiDataType_U32, &value, &low, &high, "%u", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SetItemTooltip("%s", hint);
	return changed;
}


static bool drawNrdProfile(render::NrdTuning& t, const render::NrdTuning& defaults, bool reblur, bool rays)
{
	bool changed = false;
	const auto slider = [&](const char* label, float& value, float low, float high, const char* format, const char* hint)
	{
		changed |= ImGui::SliderFloat(label, &value, low, high, format, ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("%s", hint);
	};
	if (ImGui::SmallButton("Reset filter"))
	{
		t = defaults;
		changed = true;
	}
	ImGui::SameLine();
	ImGui::TextDisabled("%s", reblur ? "NRD REBLUR" : "NRD RELAX");
	ImGui::SeparatorText("Temporal accumulation");
	changed |= frameSlider("Max history", t.history, 0, reblur ? 63 : 255,
		"maxAccumulatedFrameNum. Longer history reduces noise but can leave trails. Zero disables accumulation.");
	changed |= frameSlider("Fast history", t.fast_history, 0, t.history,
		"maxFastAccumulatedFrameNum. Short history tracks lighting changes and limits stale samples.");
	t.fast_history = std::min(t.fast_history, t.history);
	const uint32_t max_fix = t.fast_history ? std::min(3u, t.fast_history - 1) : 0;
	t.history_fix = std::min(t.history_fix, max_fix);
	changed |= frameSlider("History fix", t.history_fix, 0, max_fix,
		"historyFixFrameNum. Spatially reconstruct newly visible surfaces for this many frames.");
	if (reblur)
		changed |= frameSlider("Stabilization", t.stabilization, 0, 63, "maxStabilizedFrameNum. Zero disables final temporal stabilization.");
	slider("Clamp sigma", t.clamp_sigma, 1.f, 3.f, "%.2f", "fastHistoryClampingSigmaScale. Lower values clamp history more aggressively.");
	if (reblur)
		slider("Antilag sigma", t.antilag_sigma, .1f, 10.f, "%.2f", "luminanceSigmaScale. Lower values react to smaller lighting changes.");

	ImGui::SeparatorText("Bright samples");
	changed |= ImGui::Checkbox("AntiFirefly", &t.anti_firefly);
	ImGui::SetItemTooltip("Extra outlier filtering. Check sparse sun and sky samples for lost brightness.");
	if (reblur)
		slider("Firefly scale", t.firefly_scale, 1.f, 3.f, "%.2f",
			"fireflySuppressorMinRelativeScale. Higher values retain more bright samples, independently of AntiFirefly.");

	ImGui::SeparatorText("Spatial filtering");
	slider("Prepass radius", t.prepass_radius, 0.f, 100.f, "%.1f px", "Pre-filter noisy input. Zero disables this blur.");
	if (reblur)
	{
		slider("Max blur radius", t.max_radius, 0.f, 100.f, "%.1f px", "maxBlurRadius. Initial radius before history converges.");
		t.min_radius = std::min(t.min_radius, t.max_radius);
		slider("Min blur radius", t.min_radius, 0.f, t.max_radius, "%.1f px", "minBlurRadius. Radius after history converges.");
		slider("Plane tolerance", t.plane_distance, .001f, .1f, "%.4f",
			"planeDistanceSensitivity. Lower values reject nearby surfaces more strongly.");
		slider("Min hit distance weight", t.min_hit_distance_weight, .001f, .2f, "%.3f",
			"minHitDistanceWeight. Higher values smooth noise across different hit distances but can soften contact shadows.");
		slider("Lobe angle fraction", t.lobe_angle_fraction, .01f, 1.f, "%.2f",
			"lobeAngleFraction. Higher values blend samples across larger normal differences and can soften surface detail.");
	}
	else
	{
		changed |= frameSlider("A-trous iterations", t.iterations, 2, 8, "atrousIterationNum. More iterations increase spatial reach and GPU cost.");
		slider("Luminance phi", t.luminance, .1f, 10.f, "%.2f", "diffusePhiLuminance. Higher values smooth across larger brightness differences.");
		slider("Depth threshold", t.depth_threshold, .0001f, .05f, "%.5f", "depthThreshold. Smaller values preserve depth discontinuities.");
		slider("Normal power", t.normal_power, .1f, 64.f, "%.1f",
			"historyFixEdgeStoppingNormalPower. Higher values reject differently oriented surfaces during history repair.");
	}
	if (rays)
	{
		ImGui::SeparatorText("Moving lights");
		changed |= ImGui::Checkbox("Shorten history", &t.responsive);
		ImGui::SetItemTooltip("Use shorter accumulation while the sun rotates or a point light moves smoothly.");
		if (t.responsive)
		{
			changed |= frameSlider("History cap", t.moving_history, 0, 63, "Upper limit for normal history during light motion.");
			t.moving_fast = std::min(t.moving_fast, t.moving_history);
			changed |= frameSlider("Fast cap", t.moving_fast, 0, t.moving_history, "Upper limit for fast history during light motion.");
		}
	}
	return changed;
}


static bool drawFilter(Pass pass, RenderPassSettings& settings)
{
	using Method = render::ESoftwareGiDenoiser;
	auto& filters = settings.denoising;
	const render::DenoisingSettings defaults{};
	if (pass == Pass::kSoftwareSpecular) return drawNrdProfile(filters.specular, defaults.specular, true, true);
	if (pass == Pass::kDeferredLighting) return drawNrdProfile(filters.sky, defaults.sky, false, false);
	if (pass == Pass::kSsao) return drawNrdProfile(filters.ao, defaults.ao, false, false);
	if (settings.indirect_diffuse.denoiser == Method::kReblur)
	{
		const auto resolution = settings.indirect_diffuse.resolution;
		if (render::getSoftwareGiPixelTraceDivisor(resolution) > 1)
		{
			const auto tuning = filters.getGiReblurTuning(resolution);
			ImGui::TextDisabled("Trace grid   Prepass %.1f px   Max blur %.1f px", tuning.prepass_radius, tuning.max_radius);
			ImGui::SetItemTooltip("Prepass and maximum blur use Full pixels. Half and Quarter scale them to the trace grid.");
		}
		return drawNrdProfile(filters.gi_reblur, defaults.gi_reblur, true, true);
	}
	if (settings.indirect_diffuse.denoiser == Method::kRelax) return drawNrdProfile(filters.gi_relax, defaults.gi_relax, false, true);

	bool changed = false;
	if (ImGui::SmallButton("Reset filter"))
	{
		filters.bilateral_samples = defaults.bilateral_samples;
		filters.bilateral_moving_samples = defaults.bilateral_moving_samples;
		changed = true;
	}
	changed |= frameSlider("History samples", filters.bilateral_samples, 0, 256, "Sample budget for Temporal + Bilateral.");
	changed |= frameSlider("Light edit samples", filters.bilateral_moving_samples, 0, 256, "Sample cap while lighting changes.");
	return changed;
}


void drawDenoisers(render::IRenderer& renderer)
{
	auto settings = renderer.getRenderSettings().passes;
	bool changed = false;
	const auto group = [&](Pass pass, const char* name, bool enabled)
	{
		if (!ImGui::BeginMenu(name, enabled)) return;
		ImGui::PushItemWidth(12.f * ImGui::GetFontSize());
		changed |= drawFilter(pass, settings);
		ImGui::PopItemWidth();
		ImGui::EndMenu();
	};
	const auto& diffuse = settings.indirect_diffuse;
	group(Pass::kGlobalIllumination, "Software GI", diffuse.enabled && diffuse.software_gi);
	group(Pass::kSoftwareSpecular, "Software Specular", settings.indirect_specular.software_specular);
	group(Pass::kDeferredLighting, "Diffuse Sky", diffuse.sky_visibility && diffuse.sky_nrd_relax);
	group(Pass::kSsao, "XeGTAO", settings.ambient_occlusion.enabled && renderer.getRenderSettings().ambient_occlusion == AoMethod::kXeGtao &&
		settings.ambient_occlusion.xegtao_denoise == render::EXeGtaoDenoise::kNrdRelax);
	if (changed) renderer.setPassSettings(settings);
}


static bool drawSsgiTraceMethod(render::RenderPassSettings& settings)
{
	int method = static_cast<int>(settings.indirect_diffuse.ssgi_trace_method);
	const bool changed = ImGui::Combo("Screen trace method", &method, "Linear\0AMD FidelityFX SSSR\0");
	if (changed)
	{
		settings.indirect_diffuse.ssgi_trace_method = static_cast<render::ESsgiTraceMethod>(method);
		settings.indirect_diffuse.ssgi_max_trace_distance = std::min(settings.indirect_diffuse.ssgi_max_trace_distance,
			render::getSsgiMaxTraceDistance(settings.indirect_diffuse.ssgi_trace_method));
	}
	ImGui::SetItemTooltip("FidelityFX uses hierarchical depth traversal and supports longer screen-space rays.");
	return changed;
}


static bool drawScreenSpaceNoisePattern(render::EScreenSpaceNoisePattern& pattern)
{
	int selected = static_cast<int>(pattern);
	if (!ImGui::Combo("Noise pattern", &selected, "IGN\0" "2D Blue Noise\0"))
	{
		return false;
	}
	pattern = static_cast<render::EScreenSpaceNoisePattern>(selected);
	return true;
}


static bool drawSampleCount(const char* label, uint32_t& count, std::span<const uint32_t> options)
{
	char preview[16];
	std::snprintf(preview, sizeof(preview), "%u", count);
	if (!ImGui::BeginCombo(label, count == 0 ? "Auto" : preview))
	{
		return false;
	}

	bool changed = false;
	for (const uint32_t option : options)
	{
		char option_label[16];
		std::snprintf(option_label, sizeof(option_label), "%u", option);
		const bool selected = option == count;
		if (ImGui::Selectable(option == 0 ? "Auto" : option_label, selected) && !selected)
		{
			count = option;
			changed = true;
		}
		if (selected)
		{
			ImGui::SetItemDefaultFocus();
		}
	}
	ImGui::EndCombo();
	return changed;
}


static bool drawRayTracingGeometryLod(RenderPassSettings& settings)
{
	constexpr std::array kLabels = { "High (LOD0)", "Medium (LOD1)", "Low (LOD2)" };
	const auto tooltip = [&](size_t index)
	{
		if (ImGui::BeginItemTooltip())
		{
			ImGui::TextUnformatted(kLabels[index]);
			ImGui::TextDisabled("Changing LOD rebuilds the shared BVH and resets history.");
			ImGui::TextDisabled("Missing mesh LODs use finer geometry.");
			ImGui::EndTooltip();
		}
	};
	const size_t lod = std::min(static_cast<size_t>(settings.ray_tracing.geometry_lod), kLabels.size() - 1);
	if (!ImGui::BeginCombo("Ray Tracing Geometry LOD", kLabels[lod]))
	{
		tooltip(lod);
		return false;
	}

	bool changed = false;
	for (size_t index = 0; index < kLabels.size(); ++index)
	{
		const bool selected = index == lod;
		if (ImGui::Selectable(kLabels[index], selected) && !selected)
		{
			settings.ray_tracing.geometry_lod = static_cast<render::ERayTracingGeometryLod>(index);
			changed = true;
		}
		if (selected)
		{
			ImGui::SetItemDefaultFocus();
		}
		tooltip(index);
	}
	ImGui::EndCombo();
	return changed;
}


static const char* getRayTraceResolutionLabel(render::ESoftwareGiPixelResolution resolution)
{
	using render::ESoftwareGiPixelResolution;
	switch (resolution)
	{
	case ESoftwareGiPixelResolution::kFull: return "Full";
	case ESoftwareGiPixelResolution::kHalf: return "Half";
	case ESoftwareGiPixelResolution::kQuarter: return "Quarter";
	case ESoftwareGiPixelResolution::kAdaptive: return "Adaptive 2x2";
	case ESoftwareGiPixelResolution::kAdaptive4x4: return "Adaptive 4x4";
	case ESoftwareGiPixelResolution::k1080p: return "Fixed 1080p";
	default: return "Unknown";
	}
}


static bool usesDxr(const render::IRenderer& renderer)
{
	return renderer.getRayTracingSelection().active == render::ERayTracingBackend::kDxr;
}


bool drawRenderQuality(const render::IRenderer& renderer, RenderPassSettings& settings, RenderQualityScope scope,
	RenderQualityPreferences& preferences)
{
	using Quality = ERenderQuality;
	const auto selected = getRenderQuality(settings, scope);
	constexpr auto& kLabels = RenderQualityPreferences::kLabels;
	bool changed = false;
	if (ImGui::BeginCombo("Render quality", kLabels[static_cast<int>(selected)]))
	{
		for (auto quality : { Quality::kLow, Quality::kMedium, Quality::kHigh })
		{
			const bool active = selected == quality;
			if (ImGui::Selectable(kLabels[static_cast<int>(quality)], active))
			{
				applyRenderQuality(settings, scope, quality);
				preferences.remember(scope.pass, quality, scope.all);
				ImGui::MarkIniSettingsDirty();
				changed = true;
			}
			if (scope.all && ImGui::BeginItemTooltip())
			{
				auto preview = settings;
				applyRenderQuality(preview, scope, quality);
				const auto& diffuse = preview.indirect_diffuse;
				ImGui::Text("Tracing grid  %s per axis", getRayTraceResolutionLabel(preview.indirect_specular.resolution));
				if (diffuse.enabled && diffuse.software_gi)
				{
					ImGui::TextUnformatted(diffuse.usesScreenReuse() ? "GI  1 hit with screen reuse" : "GI  2 hits with full BRDF");
				}
				const bool scene = preview.shadows.directional_filter_limit == render::EDirectionalFilterLimit::kScene;
				ImGui::Text("Sun shadows  %s", scene ? "Scene filter" : "Up to PCF");
				ImGui::EndTooltip();
			}
			if (active)
			{
				ImGui::SetItemDefaultFocus();
			}
		}
		ImGui::EndCombo();
	}
	if (scope.all)
	{
		ImGui::TextDisabled("Geometry, shadows, GI, reflections, AO and FXAA");
		ImGui::TextDisabled("Methods and enabled passes stay unchanged.");
	}
	if (scope.all || scope.pass == Pass::kGBuffer || scope.pass == Pass::kDepthPrepass)
	{
		ImGui::Text("Mesh LOD error  %.1f px", settings.geometry.lod_error_pixels);
		ImGui::SetItemTooltip("Shared by Depth Prepass and G-buffer. Larger errors allow coarser meshes.");
	}
	if (scope.all || scope.pass == Pass::kDirectionalShadows)
	{
		using Limit = render::EDirectionalFilterLimit;
		const auto limit = settings.shadows.directional_filter_limit;
		ImGui::Text("Sun shadows  %s", limit == Limit::kScene ? "Scene filter" : limit == Limit::kPcf ? "Up to PCF" : "Hard");
	}
	if (scope.all || scope.pass == Pass::kPostprocess || scope.pass == Pass::kFxaa)
	{
		const auto& post = settings.postprocess;
		ImGui::Text("FXAA  %u steps%s", post.anti_aliasing.fxaa_search_steps, post.isFxaaActive() ? "" : " (inactive)");
	}
	if (scope.all || scope.pass == Pass::kGlobalIllumination)
	{
		if (settings.indirect_diffuse.software_gi)
		{
			const auto& diffuse = settings.indirect_diffuse;
			ImGui::Text("Diffuse  %s  |  %u spp  |  %u %s", getRayTraceResolutionLabel(diffuse.resolution),
				diffuse.rays_per_pixel, diffuse.bounces, diffuse.bounces == 1 ? "hit" : "hits");
			if (!diffuse.enabled)
			{
				ImGui::TextDisabled("Software GI inactive");
			}
			else if (diffuse.bounces > 1)
			{
				ImGui::Text("Bounces  %s", diffuse.usesBrdfBounces() ? "Full BRDF" : "Diffuse");
				if (!usesDxr(renderer))
				{
					using Compaction = render::ERayCompactionMode;
					const auto mode = settings.ray_tracing.compaction;
					const char* label = mode == Compaction::kAnyHitAndBounces ? "Any Hit + Bounces" : mode == Compaction::kAnyHit ? "Any Hit" : "Off";
					ImGui::Text("Ray compaction  %s", label);
					ImGui::SetItemTooltip("Shared by Software GI and Software Specular. Change it in Ray Tracing.");
				}
			}
			if (diffuse.enabled && diffuse.requestsScreenReuse())
			{
				ImGui::TextDisabled("Screen reuse limits presets to one hit.");
			}
		}
		else if (settings.indirect_diffuse.ssgi)
		{
			ImGui::Text("SSGI  %u rays", settings.indirect_diffuse.ssgi_ray_count);
		}
	}
	if (scope.all || scope.pass == Pass::kSoftwareSpecular)
	{
		ImGui::Text("Specular  %s", getRayTraceResolutionLabel(settings.indirect_specular.resolution));
	}
	if ((scope.all || scope.pass == Pass::kSsr) && settings.indirect_specular.ssr_trace_method == render::ESsgiTraceMethod::kLinear)
	{
		if (settings.indirect_specular.ssr_step_count == render::kAutoSsrStepCount)
		{
			ImGui::TextUnformatted("SSR  Auto");
		}
		else
		{
			ImGui::Text("SSR  %u steps", settings.indirect_specular.ssr_step_count);
		}
	}
	if (scope.all || scope.pass == Pass::kSsao)
	{
		if (scope.ao == AoMethod::kXeGtao)
		{
			ImGui::Text("XeGTAO  %u / 4", settings.ambient_occlusion.xegtao_quality + 1);
		}
		else
		{
			ImGui::Text("SSAO  %u samples", settings.ambient_occlusion.ssao_sample_count);
		}
	}
	if (scope.all || scope.pass == Pass::kPointShadows)
	{
		ImGui::Text("Point shadows  %s", !settings.shadows.point_filtering ? "Hard" : settings.shadows.point_pcss ? "PCSS" : "PCF");
	}
	return changed;
}


static bool drawRayTraceResolution(render::IRenderer& renderer, render::ESoftwareGiPixelResolution& value, bool allow_fixed)
{
	using render::ESoftwareGiPixelResolution;
	constexpr std::array kResolutions = { ESoftwareGiPixelResolution::kFull, ESoftwareGiPixelResolution::kHalf,
		ESoftwareGiPixelResolution::kQuarter, ESoftwareGiPixelResolution::kAdaptive, ESoftwareGiPixelResolution::kAdaptive4x4,
		ESoftwareGiPixelResolution::k1080p };
	const size_t count = allow_fixed ? kResolutions.size() : kResolutions.size() - 1;
	const auto end = kResolutions.begin() + count;
	const auto selected = std::find(kResolutions.begin(), end, value);
	const size_t resolution = selected == end ? 0 : static_cast<size_t>(selected - kResolutions.begin());
	const render::RenderSettings& render_settings = renderer.getRenderSettings();
	char labels[kResolutions.size()][32];
	uint32_t pixels[kResolutions.size()]{};
	for (size_t index = 0; index < count; ++index)
	{
		const auto [width, height] = render::getSoftwareGiPixelTraceSize(render_settings.render_width, render_settings.render_height,
			kResolutions[index]);
		std::snprintf(labels[index], sizeof(labels[index]), "%u x %u (%s)", width, height, getRayTraceResolutionLabel(kResolutions[index]));
		pixels[index] = width * height;
	}

	const auto tooltip = [&](size_t index)
	{
		if (ImGui::BeginItemTooltip())
		{
			const uint32_t block_size = render::getAdaptiveRayBlockSize(kResolutions[index]);
			if (block_size > 1)
			{
				ImGui::Text("Coherent %u x %u blocks trace one receiver.", block_size, block_size);
				ImGui::TextUnformatted(block_size == 4 ? "Blocks split into 2 x 2 and individual receivers at discontinuities." :
					"Surface edges retain full resolution.");
				if (!allow_fixed)
				{
					ImGui::TextUnformatted("Sharp reflections and SSR contributions retain individual samples.");
				}
				ImGui::TextDisabled("Up to %.2f%% fewer primary rays in coherent blocks. Actual cost depends on the scene.",
					100.0f * (1.0f - 1.0f / static_cast<float>(block_size * block_size)));
				ImGui::TextDisabled("Changing the adaptive block size resets temporal history.");
				ImGui::EndTooltip();
				return;
			}
			const float difference = pixels[0] ? 100.0f * (static_cast<float>(pixels[index]) / pixels[0] - 1.0f) : 0.0f;
			ImGui::Text("Trace pixels  %+.1f%% vs Full", difference);
			ImGui::TextDisabled(kResolutions[index] == ESoftwareGiPixelResolution::k1080p ?
				"Fixed stays at 1920 x 1080 when the viewport resizes." : "Relative to render size, capped at 1920 x 1080.");
			ImGui::TextDisabled("Changing trace size resets temporal history.");
			ImGui::EndTooltip();
		}
	};
	if (!ImGui::BeginCombo("Trace Resolution", labels[resolution]))
	{
		tooltip(resolution);
		return false;
	}

	bool changed = false;
	for (size_t index = 0; index < count; ++index)
	{
		const bool is_selected = index == resolution;
		if (ImGui::Selectable(labels[index], is_selected) && !is_selected)
		{
			value = kResolutions[index];
			changed = true;
		}
		if (is_selected)
		{
			ImGui::SetItemDefaultFocus();
		}
		tooltip(index);
	}
	ImGui::EndCombo();
	return changed;
}


static const char* reflectionModeLabel(render::EReflectionMethod method)
{
	using enum render::EReflectionMethod;
	switch (method)
	{
	case kSsr: return "SSR only";
	case kSoftware: return "Software only";
	case kHybrid: return "SSR + Software (reuse)";
	case kSeparate: return "SSR + Software (separate)";
	case kNone: return "Off";
	}
	return "";
}


static bool drawReflectionMode(RenderPassSettings& settings)
{
	using enum render::EReflectionMethod;
	auto& specular = settings.indirect_specular;
	const auto requested = getConfiguredReflectionMethod(specular);
	if (!ImGui::BeginCombo("Reflection mode", reflectionModeLabel(requested)))
	{
		ImGui::SetItemTooltip("Controls both SSR and Software Specular. Each pass can also be toggled in the Render Graph.");
		return false;
	}

	bool changed = false;
	for (const auto mode : { kNone, kSsr, kSoftware, kHybrid, kSeparate })
	{
		const bool selected = mode == requested;
		if (ImGui::Selectable(reflectionModeLabel(mode), selected) && !selected)
		{
			selectReflectionMethod(specular, mode);
			changed = true;
		}
		if (mode == kHybrid) ImGui::SetItemTooltip("Reuse confident SSR hits. Trace only unresolved reflections against the scene.");
		if (mode == kSeparate) ImGui::SetItemTooltip("Trace both paths independently before combining them.");
		if (selected) ImGui::SetItemDefaultFocus();
	}
	ImGui::EndCombo();
	return changed;
}


static bool drawBvhGeometry(RenderPassSettings& settings)
{
	bool changed = false;
	int bvh_mode = static_cast<int>(settings.ray_tracing.bvh_mode);
	changed |= ImGui::Combo("Ray Tracing BVH", &bvh_mode,
		"Flat BVH\0Compressed BVH4\0Compressed Wide BLAS/TLAS\0");
	if (changed)
	{
		settings.ray_tracing.bvh_mode = static_cast<render::ERayTracingBvhMode>(bvh_mode);
	}
	ImGui::SetItemTooltip("Compressed Wide BLAS/TLAS partitions static triangles and keeps movable meshes instanced. "
		"Compressed BVH4 prioritizes tracing speed. Compressed Wide BLAS/TLAS minimizes hierarchy memory. "
		"Changing the mode rebuilds the BVH and resets denoiser history.");
	if (settings.ray_tracing.bvh_mode == render::ERayTracingBvhMode::kSpatialSharedWide)
	{
		changed |= drawSampleCount("Triangles per cluster (max)", settings.ray_tracing.cluster_triangles,
			render::kRayTracingClusterTriangleCounts);
		ImGui::SetItemTooltip("Maximum static triangles per spatial BLAS. Smaller clusters reduce bounds size but increase TLAS entries.");
		ImGui::TextDisabled("Shared compressed BVH4 nodes and triangle leaves.");
	}
	if (settings.ray_tracing.bvh_mode == render::ERayTracingBvhMode::kCompressedWide4)
	{
		changed |= drawSampleCount("Triangles per leaf (max)", settings.ray_tracing.leaf_triangles, render::kRayTracingLeafTriangleCounts);
		ImGui::SetItemTooltip("Group small subtrees into triangle leaves. Larger leaves may reduce traversal at the cost of more triangle tests. "
			"Changing the limit rebuilds the BVH and resets denoiser history.");
	}
	return changed;
}


static bool drawPrimaryTraversal(RenderPassSettings& settings)
{
	bool changed = false;
	int sorting = static_cast<int>(settings.ray_tracing.sorting);
	if (ImGui::Combo("Primary Ray Sorting", &sorting, "Off\0Origin + Direction\0"))
	{
		settings.ray_tracing.sorting = static_cast<render::ERaySortingMode>(sorting);
		changed = true;
	}
	ImGui::SetItemTooltip("Group active diffuse and specular primary rays into coherent buckets before traversal, then restore hit order.");
	return changed;
}


static bool drawRayCompaction(RenderPassSettings& settings)
{
	bool changed = false;
	int compaction = static_cast<int>(settings.ray_tracing.compaction);
	if (ImGui::Combo("Ray Compaction", &compaction, "Off\0Any Hit\0Any Hit + Bounces\0"))
	{
		settings.ray_tracing.compaction = static_cast<render::ERayCompactionMode>(compaction);
		changed = true;
	}
	ImGui::SetItemTooltip("Pack active shadow and sky rays. Any Hit + Bounces also packs diffuse and specular secondary rays. "
		"Primary sorting packs its own rays.");
	return changed;
}


static const char* getPairingLabel(render::ERayPairingState state)
{
	using enum render::ERayPairingState;
	switch (state)
	{
	case kOff: return "Off";
	case kPaired: return "Paired";
	case kMissingDiffuse: return "Software GI inactive";
	case kMissingSpecular: return "Software Specular inactive";
	case kNotRecorded: return "No paired batch recorded";
	case kMissingPrimary: return "Primary rays not paired";
	case kSkyOnly: return "Sky-only view";
	case kReprojection: return "Screen hit reprojection";
	case kHitCache: return "Hit cache eligible";
	case kNoShadowSource: return "No shadow-casting light";
	case kSunCsm: return "Sun CSM reuse enabled";
	}
	return "Unknown";
}


static bool drawRayPairing(render::RayTracingSettings& rays, const render::RayPairingStatus& last)
{
	int mode = rays.pair_gi_specular_shadows ? 2 : rays.pair_gi_specular_primary_rays ? 1 : 0;
	const bool changed = ImGui::Combo("Ray pairing", &mode, "Off\0Primary\0Primary + eligible shadows\0");
	ImGui::SetItemTooltip("Batch GI and specular primary rays. Shadows require paired primaries. "
		"Hit cache eligibility or screen hit reprojection prevents shadow pairing. Sun pairing also requires CSM reuse off.");
	if (changed)
	{
		rays.pair_gi_specular_primary_rays = mode != 0;
		rays.pair_gi_specular_shadows = mode == 2;
	}
	using enum render::ERayPairingState;
	if (!mode && last.primary == kOff) return changed;
	ImGui::TextDisabled("Pairing last frame");
	const auto row = [](const char* name, render::ERayPairingState state)
	{
		ImGui::TextUnformatted(name);
		ImGui::SameLine(8.f * ImGui::GetFontSize());
		const auto color = state == kPaired ? kNormalMetricColor : state == kOff ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) :
			kElevatedMetricColor;
		ImGui::TextColored(color, "%s", getPairingLabel(state));
	};
	row("Primary", last.primary);
	row("Sun shadows", last.sun);
	row("Point shadows", last.point);
	return changed;
}


static bool drawShadowTraversal(bool sun, RenderPassSettings& settings, const render::IRenderer& renderer)
{
	bool changed = !usesDxr(renderer) && drawRayCompaction(settings);
	if (sun)
	{
		changed |= ImGui::Checkbox("Reuse Sun CSM", &settings.ray_tracing.sun_csm);
		ImGui::SetItemTooltip("Reuse confirmed CSM blockers at diffuse and specular hits. Trace clear, uncovered, or ambiguous samples.");
	}
	changed |= drawRayPairing(settings.ray_tracing, renderer.getPassFrameStatus().ray_pairing);
	return changed;
}


static bool drawSharedRayTracingSettings(RenderPassSettings& settings, const render::IRenderer& renderer)
{
	const bool dxr = usesDxr(renderer);
	ImGui::SeparatorText("Shared ray tracing");
	bool changed = ImGui::SmallButton("Reset shared tracing");
	if (changed)
	{
		auto& rays = settings.ray_tracing;
		if (dxr)
		{
			const render::RayTracingSettings defaults{};
			rays.geometry_lod = defaults.geometry_lod;
			rays.hit_lighting_cache = defaults.hit_lighting_cache;
			rays.sky_bounce_cache = defaults.sky_bounce_cache;
			rays.sun_csm = defaults.sun_csm;
			rays.pair_gi_specular_primary_rays = defaults.pair_gi_specular_primary_rays;
			rays.pair_gi_specular_shadows = defaults.pair_gi_specular_shadows;
		}
		else rays = {};
	}
	if (!dxr)
	{
		changed |= drawBvhGeometry(settings);
		changed |= drawPrimaryTraversal(settings);
	}
	changed |= drawShadowTraversal(true, settings, renderer);
	return changed;
}


static bool drawPassSettings(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer,
	RenderPassSettings& settings)
{
	bool changed = false;
	if (pass.pass == Pass::kGBuffer || pass.pass == Pass::kDepthPrepass)
	{
		changed |= ImGui::SliderFloat("Mesh LOD error", &settings.geometry.lod_error_pixels, 1.0f, 4.0f, "%.1f px", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Shared by Depth Prepass and G-buffer. Larger errors allow coarser meshes.");
	}
	else if (pass.pass == Pass::kPostprocess || pass.pass == Pass::kFxaa)
	{
		int steps = static_cast<int>(settings.postprocess.anti_aliasing.fxaa_search_steps);
		if (ImGui::SliderInt("FXAA search steps", &steps, 1, 8, "%d", ImGuiSliderFlags_AlwaysClamp))
		{
			settings.postprocess.anti_aliasing.fxaa_search_steps = static_cast<uint32_t>(steps);
			changed = true;
		}
		ImGui::SetItemTooltip("Maximum search distance along each side of an edge. Only affects FXAA.");
	}
	else if (pass.pass == Pass::kGpuMeshCulling)
	{
		changed |= ImGui::Checkbox("Hi-Z occlusion culling", &settings.geometry.gpu_occlusion_culling);
		ImGui::SetItemTooltip("Re-tests opaque bounds against the current depth prepass before G-buffer submission.");
		const std::optional<render::GpuMeshCullingStats> stats = settings.geometry.gpu_mesh_culling
			? renderer.getGpuMeshCullingStats() : std::nullopt;
		if (stats)
		{
			ImGui::Text("Total instances  %u", stats->total_instances);
			ImGui::Text("Visible instances  %u", stats->visible_instances);
			ImGui::Text("Occluded instances  %u", stats->occluded_instances);
		}
		else
		{
			ImGui::TextDisabled(settings.geometry.gpu_mesh_culling ? "No completed culling sample" : "Culling disabled");
		}
	}
	else if (pass.pass == Pass::kPointLightCulling)
	{
		const std::optional<render::PointLightCullingStats> stats = settings.direct.tiled_point_lights
			? renderer.getPointLightCullingStats() : std::nullopt;
		if (stats)
		{
			ImGui::Text("Checked lights  %u", stats->checked_lights);
			ImGui::Text("Lights in any tile  %u", stats->lights_in_tiles);
		}
		else
		{
			ImGui::TextDisabled(settings.direct.tiled_point_lights ? "No completed culling sample" : "Culling disabled");
		}
	}
	else if (pass.pass == Pass::kDirectionalShadows)
	{
		scene::DirectionalLight& light = scene.getDirectionalLight();
		ImGui::DragFloat("Coverage width", &light.shadow_width, 0.1f, 0.1f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::DragFloat("Cascade distance", &light.cascade_shadow_distance, 1.0f, 0.0f, 1000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Zero uses a single shadow map.");
		int limit = static_cast<int>(settings.shadows.directional_filter_limit);
		if (ImGui::Combo("Filter limit", &limit, "Hard\0Up to PCF\0Scene filter\0"))
		{
			settings.shadows.directional_filter_limit = static_cast<render::EDirectionalFilterLimit>(limit);
			changed = true;
		}
		ImGui::SetItemTooltip("Caps the scene filter at render time. The light keeps its authored filter.");
		int shadow_filter = static_cast<int>(light.shadow_filter);
		if (ImGui::Combo("Scene shadow filter", &shadow_filter, "PCF\0PCSS\0Unfiltered\0"))
		{
			light.shadow_filter = static_cast<scene::EShadowFilter>(shadow_filter);
		}
		ImGui::SetItemTooltip("Unfiltered uses one point-sampled depth comparison.");
		if (light.shadow_filter == scene::EShadowFilter::kPcss)
		{
			ImGui::DragFloat("Light angular radius (deg)", &light.shadow_light_angular_radius_degrees,
				0.05f, 0.0f, scene::kMaxShadowLightAngularRadiusDegrees, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Larger angles widen the penumbra. Zero uses PCF.");
		}
		ImGui::DragFloat("Depth bias", &light.shadow_depth_bias, 0.0001f, 0.0f, 1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::DragFloat("Normal bias", &light.shadow_normal_bias, 0.0001f, 0.0f, 1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
		float center[] = { light.shadow_center.x, light.shadow_center.y, light.shadow_center.z };
		if (ImGui::DragFloat3("Coverage center", center, 0.1f))
		{
			light.shadow_center = { center[0], center[1], center[2] };
		}
	}
	else if (pass.pass == Pass::kPointShadows)
	{
		constexpr uint32_t kMinimumBudget = 0;
		uint32_t budget = scene.getPointShadowMapBudget();
		if (ImGui::SliderScalar("Cubemap budget", ImGuiDataType_U32, &budget, &kMinimumBudget, &scene::kMaxPointShadowMaps, "%u",
			ImGuiSliderFlags_AlwaysClamp))
		{
			scene.setPointShadowMapBudget(budget);
		}
		ImGui::SetItemTooltip("Maximum number of point lights that render six shadow faces each frame.");
		using scene::EShadowFilter;
		const EShadowFilter filtered_mode = settings.shadows.point_pcss ? EShadowFilter::kPcss : EShadowFilter::kPcf;
		int shadow_filter = static_cast<int>(settings.shadows.point_filtering ? filtered_mode : EShadowFilter::kUnfiltered);
		if (ImGui::Combo("Scene shadow filter", &shadow_filter, "PCF\0PCSS\0Unfiltered\0"))
		{
			const EShadowFilter selected_filter = static_cast<EShadowFilter>(shadow_filter);
			settings.shadows.point_filtering = selected_filter != EShadowFilter::kUnfiltered;
			if (settings.shadows.point_filtering)
			{
				settings.shadows.point_pcss = selected_filter == EShadowFilter::kPcss;
			}
			changed = true;
		}
		ImGui::SetItemTooltip("PCSS uses Source Radius in the Point lights window. Unfiltered uses one point-sampled depth comparison.");
		constexpr uint32_t kMinimumStrength = 0;
		changed |= ImGui::SliderScalar("Shadow Strength", ImGuiDataType_U32, &settings.shadows.point_strength_percent,
			&kMinimumStrength, &render::kMaxPointShadowStrengthPercent, "%u%%", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Lower values let more direct point light reach shadowed surfaces.");
	}
	else if (pass.pass == Pass::kDeferredLighting)
	{
		changed |= ImGui::Checkbox("Specular anti-aliasing", &settings.indirect_specular.anti_aliasing);
		changed |= ImGui::Checkbox("Diffuse Sky HDR", &settings.indirect_diffuse.sky_visibility);
		if (settings.indirect_diffuse.sky_visibility)
		{
			ImGui::TextDisabled("Uses Software GI trace resolution and rays per pixel.");
			changed |= drawRayTracingGeometryLod(settings);
			changed |= ImGui::Checkbox("NRD RELAX sky irradiance", &settings.indirect_diffuse.sky_nrd_relax);
			ImGui::SetItemTooltip("Filter the directional HDR sky lighting used by Diffuse IBL.");
			if (ImGui::Button("Preview Diffuse Sky HDR"))
			{
				renderer.setPassResourcePreview(Resource::kDiffuseSkyIrradiance);
			}
			ImGui::SetItemTooltip("Includes Sky Intensity and sky filtering, before material response.");
		}
		if (renderer.getPassResourcePreview() == Resource::kDiffuseSkyIrradiance)
		{
			if (ImGui::Button("Return to Final"))
			{
				renderer.setDebugView(DebugView::kFinal);
			}
		}
	}
	else if (pass.pass == Pass::kSsgi)
	{
		constexpr uint32_t kRayCounts[] = { render::kMinSsgiRayCount, 8, 16, render::kMaxSsgiRayCount };
		changed |= drawSampleCount("Ray count", settings.indirect_diffuse.ssgi_ray_count, kRayCounts);
		changed |= drawSsgiTraceMethod(settings);
		changed |= ImGui::DragFloat("Max Trace Distance", &settings.indirect_diffuse.ssgi_max_trace_distance, 0.1f,
			render::kMinSsgiTraceDistance, render::getSsgiMaxTraceDistance(settings.indirect_diffuse.ssgi_trace_method),
				"%.1f m", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SeparatorText("Sampling and history");
		changed |= ImGui::Checkbox("Temporal accumulation", &settings.indirect_diffuse.ssgi_temporal);
		changed |= drawScreenSpaceNoisePattern(settings.indirect_diffuse.ssgi_noise_pattern);
	}
	else if (pass.pass == Pass::kSky)
	{
		bool show_sun_disk = scene.showsSunDisk();
		if (ImGui::Checkbox("Show sun disk", &show_sun_disk))
		{
			scene.setShowSunDisk(show_sun_disk);
		}
		ImGui::SetItemTooltip("Show the sun in the sky at the directional light angle.");
	}
	else if (pass.pass == Pass::kSsr)
	{
		int method = static_cast<int>(settings.indirect_specular.ssr_trace_method);
		if (ImGui::Combo("Screen trace method", &method, "Linear\0AMD FidelityFX SSSR\0"))
		{
			settings.indirect_specular.ssr_trace_method = static_cast<render::ESsgiTraceMethod>(method);
			changed = true;
		}
		ImGui::BeginDisabled(settings.indirect_specular.ssr_trace_method == render::ESsgiTraceMethod::kFidelityFxSssr);
		changed |= drawScreenSpaceNoisePattern(settings.indirect_specular.ssr_noise_pattern);
		constexpr uint32_t kStepCounts[] = { render::kAutoSsrStepCount, render::kMinSsrStepCount, 32, 64, 128, render::kMaxSsrStepCount };
		changed |= drawSampleCount("Trace steps", settings.indirect_specular.ssr_step_count, kStepCounts);
		ImGui::SetItemTooltip("Auto uses a 5 cm step. Fixed counts distribute probes over the trace distance.");
		ImGui::EndDisabled();
		changed |= ImGui::DragFloat("Max Trace Distance", &settings.indirect_specular.ssr_max_trace_distance, 0.05f,
			render::kMinSsrTraceDistance, render::kMaxSsrTraceDistance, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
	}
	else if (pass.pass == Pass::kSoftwareSpecular)
	{
		changed |= drawRayTracingGeometryLod(settings);
		changed |= drawRayTraceResolution(renderer, settings.indirect_specular.resolution, false);
		changed |= drawSharedRayTracingSettings(settings, renderer);
	}
	else if (pass.pass == Pass::kTaa)
	{
		using render::ETaaImplementation;
		int implementation = renderer.getRenderSettings().taa_implementation == ETaaImplementation::kCompute ? 1 : 0;
		if (ImGui::Combo("Implementation", &implementation, "Raster\0Compute\0"))
		{
			renderer.setTaaImplementation(implementation == 1 ? ETaaImplementation::kCompute : ETaaImplementation::kRaster);
		}
		changed |= ImGui::Checkbox("Projection jitter", &settings.postprocess.anti_aliasing.taa_jitter);
		using render::ETaaDebugView;
		int debug_view = static_cast<int>(settings.postprocess.anti_aliasing.taa_debug_view);
		if (ImGui::Combo("History debug view", &debug_view, "Off\0History weight\0History decision\0"))
		{
			settings.postprocess.anti_aliasing.taa_debug_view = static_cast<ETaaDebugView>(debug_view);
			changed = true;
		}
		if (settings.postprocess.anti_aliasing.taa_debug_view == ETaaDebugView::kHistoryDecision)
		{
			ImGui::TextUnformatted("Green: accepted | Yellow: color clamped");
			ImGui::TextUnformatted("Gray: no history | Blue: off-screen | Red: depth mismatch");
		}
	}
	else if (pass.pass == Pass::kExposure)
	{
		auto& exposure = settings.postprocess.exposure;
		changed |= ImGui::Checkbox("Auto exposure", &exposure.automatic);
		const char* exposure_label = exposure.automatic ? "Compensation (EV)" : "Exposure (EV)";
		changed |= ImGui::SliderFloat(exposure_label, &exposure.ev, scene::kMinExposureEv, scene::kMaxExposureEv,
			"%.1f", ImGuiSliderFlags_AlwaysClamp);
		if (exposure.automatic)
		{
			changed |= ImGui::DragFloat("Brighten (entering shade)", &exposure.brighten_rate, 0.05f,
				render::kMinExposureAdaptationRate, render::kMaxExposureAdaptationRate, "%.2f 1/s", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Rate at which exposure increases when entering a darker area.");
			changed |= ImGui::DragFloat("Darken (entering sun)", &exposure.darken_rate, 0.05f,
				render::kMinExposureAdaptationRate, render::kMaxExposureAdaptationRate, "%.2f 1/s", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Rate at which exposure decreases when entering a brighter area.");
		}
	}
	else
	{
		ImGui::TextDisabled("No adjustable parameters.");
	}
	return changed;
}


static void drawMethodFrameStatus(render::ERenderPassStatus state, const char* active, bool matches_configured)
{
	using State = render::ERenderPassStatus;
	ImGui::TextDisabled("Last frame");
	ImGui::SameLine();
	const ImVec4 status_color = state == State::kDisabled || state == State::kPending ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) :
		(wasPassScheduled(state) && matches_configured ? kNormalMetricColor : kElevatedMetricColor);
	ImGui::TextColored(status_color, "%s", active);
}


static void drawReflectionFrameStatus(const render::RenderPassFrameStatus& frame, const render::IndirectSpecularSettings& settings,
	Pass pass)
{
	using enum render::EReflectionMethod;
	const auto requested = getConfiguredReflectionMethod(settings);
	const auto state = frame.get(pass);
	const char* label = frame.reflection_method == kNone ? getPassStatusLabel(state) : reflectionModeLabel(frame.reflection_method);
	drawMethodFrameStatus(state, label, frame.reflection_method == requested);
	if (frame.reflection_method != kNone && frame.reflection_method != requested)
	{
		for (Pass source : { Pass::kSsr, Pass::kSoftwareSpecular })
		{
			const bool enabled = source == Pass::kSsr ? settings.ssr : settings.software_specular;
			if (enabled && !wasPassScheduled(frame.get(source)))
			{
				ImGui::TextDisabled("%s  %s", findPassMapPass(source)->name, getPassStatusLabel(frame.get(source)));
			}
		}
	}
}


static void drawGiFrameStatus(const render::RenderPassFrameStatus& frame, GiMethod configured, bool enabled)
{
	using State = render::ERenderPassStatus;
	const State state = frame.get(Pass::kGlobalIllumination);
	const char* active = frame.gi_method == GiMethod::kNone ? getPassStatusLabel(state) : getGiMethodLabel(frame.gi_method);
	drawMethodFrameStatus(state, active, frame.gi_method == configured);

	const PassMask missing = enabled ? getGiMethodPasses(configured) & ~getGiMethodPasses(frame.gi_method) : 0;
	for (Pass pass : { Pass::kSsgi, Pass::kSoftwareGi })
	{
		const State pass_state = frame.get(pass);
		if ((missing & passMask(pass)) != 0 && pass_state != state && pass_state != State::kDisabled && pass_state != State::kPending &&
			!wasPassScheduled(pass_state))
		{
			ImGui::TextDisabled("%s  %s", findPassMapPass(pass)->name, getPassStatusLabel(pass_state));
		}
	}
}


static bool drawDiffuseSampling(render::IRenderer& renderer, RenderPassSettings& settings)
{
	bool changed = false;
	changed |= drawRayTraceResolution(renderer, settings.indirect_diffuse.resolution, true);
	changed |= ImGui::SliderScalar("Rays per Pixel", ImGuiDataType_U32, &settings.indirect_diffuse.rays_per_pixel,
		&render::kSoftwareGiMinRaysPerPixel, &render::kSoftwareGiMaxRaysPerPixel, "%u", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SetItemTooltip("Diffuse rays per trace pixel per frame, shared by Software GI and Diffuse Sky HDR.");
	return changed;
}


static bool drawBounceCount(RenderPassSettings& settings)
{
	auto& diffuse = settings.indirect_diffuse;
	if (!diffuse.enabled || !diffuse.software_gi)
	{
		ImGui::TextWrapped("Enable Software GI for additional bounces. Standalone reflections use one surface hit.");
		return false;
	}

	bool changed = ImGui::SliderScalar("Surface Bounces", ImGuiDataType_U32, &diffuse.bounces,
		&render::kSoftwareGiMinDiffuseBounces, &render::kSoftwareGiMaxDiffuseBounces, "%u", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SetItemTooltip("Maximum surface hits for Software GI and Software Specular, including the first hit.");
	ImGui::BeginDisabled(diffuse.bounces < 2);
	changed |= ImGui::Checkbox("Full BRDF Bounces", &diffuse.brdf_bounces);
	ImGui::SetItemTooltip("Sample diffuse and GGX with one ray at each continuation, including the final sky segment. "
		"Merges sky rays. Caches can reuse visibility and diffuse samples. GGX rays and BRDF weights remain per hit.");
	ImGui::EndDisabled();
	return changed;
}


static bool drawHybridDiffuse(RenderPassSettings& settings)
{
	auto& diffuse = settings.indirect_diffuse;
	if (!diffuse.usesScreenReuse()) return false;
	bool changed = drawSsgiTraceMethod(settings);
	changed |= ImGui::DragFloat("Screen trace distance", &diffuse.ssgi_max_trace_distance, 0.1f,
		render::kMinSsgiTraceDistance, render::getSsgiMaxTraceDistance(diffuse.ssgi_trace_method),
		"%.1f m", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SetItemTooltip("Screen-space range before tracing the same ray against scene geometry.");
	changed |= ImGui::Checkbox("Reuse confirmed screen hits", &diffuse.reproject_hits);
	ImGui::SetItemTooltip("Projects BVH hits onto the G-buffer to reuse visible surface lighting and skip secondary rays.");
	return changed;
}


static bool drawGiDenoiser(RenderPassSettings& settings)
{
	bool changed = false;
	int denoiser = static_cast<int>(settings.indirect_diffuse.denoiser);
	if (ImGui::Combo("Denoiser", &denoiser, "Temporal + Bilateral\0NVIDIA NRD (REBLUR)\0NVIDIA NRD (RELAX)\0"))
	{
		settings.indirect_diffuse.denoiser = static_cast<render::ESoftwareGiDenoiser>(denoiser);
		changed = true;
	}
	ImGui::SetItemTooltip("NRD requires the optional SDK runtime. The built-in filter is used if NRD is unavailable.");
	return changed;
}


// Display the effective value without overwriting the preference restored when BRDF sampling is turned off.
static bool drawBounceOption(const char* label, bool& value, const RenderPassSettings& settings, bool brdf_value)
{
	if (!settings.indirect_diffuse.usesBrdfBounces()) return ImGui::Checkbox(label, &value);
	ImGui::BeginDisabled();
	ImGui::Checkbox(label, &brdf_value);
	ImGui::EndDisabled();
	return false;
}


static bool drawSkyBounces(RenderPassSettings& settings)
{
	bool changed = false;
	auto& diffuse = settings.indirect_diffuse;
	ImGui::BeginDisabled(!diffuse.enabled || !diffuse.software_gi);
	changed |= ImGui::Checkbox("Sky Bounce", &diffuse.sky_bounce);
	ImGui::SetItemTooltip("Include reflected HDR environment lighting at diffuse hits.");
	ImGui::BeginDisabled(!diffuse.sky_bounce);
	changed |= drawBounceOption("Merge sky with diffuse GI bounces", diffuse.merge_sky_bounces, settings, true);
	ImGui::SetItemTooltip("Use the next closest-hit ray to sample either the sky or another surface. Changes reset diffuse GI history.");
	ImGui::EndDisabled();
	ImGui::EndDisabled();
	changed |= ImGui::Checkbox("Sky Bounce Cache", &settings.ray_tracing.sky_bounce_cache);
	ImGui::SetItemTooltip("Reuse diffuse sky samples at nearby hits. Under Full BRDF only cosine rays can share a visibility test.");
	return changed;
}


static bool drawHitCache(RenderPassSettings& settings)
{
	const bool changed = ImGui::Checkbox("Shared hit lighting cache", &settings.ray_tracing.hit_lighting_cache);
	ImGui::SetItemTooltip("Reuse indirect light and visibility for rough reflections. Full BRDF keeps GGX samples private. "
		"With 1 ray per pixel and 2 or more bounces, nearby diffuse hits on the same triangle can also share a continuation. "
		"This saves tracing time but may increase noise. Sharp reflections keep their own rays.");
	return changed;
}


static bool drawSoftwareGiSettings(render::IRenderer& renderer, RenderPassSettings& settings)
{
	bool changed = drawRayTracingGeometryLod(settings);
	changed |= drawDiffuseSampling(renderer, settings);
	changed |= drawBounceCount(settings);
	changed |= drawHybridDiffuse(settings);
	changed |= drawGiDenoiser(settings);
	changed |= drawSharedRayTracingSettings(settings, renderer);
	ImGui::SeparatorText("Diffuse sky");
	changed |= drawSkyBounces(settings);
	changed |= drawHitCache(settings);
	return changed;
}


bool drawTraceSettings(TracePage page, scene::Scene& scene, render::IRenderer& renderer, RenderPassSettings& settings)
{
	using enum TracePage;
	auto& diffuse = settings.indirect_diffuse;
	bool changed = false;
	switch (page)
	{
	case kGeometry:
		changed |= drawRayTracingGeometryLod(settings);
		if (!usesDxr(renderer)) changed |= drawBvhGeometry(settings);
		break;
	case kTraversal:
		if (!usesDxr(renderer)) changed |= drawPrimaryTraversal(settings);
		changed |= drawShadowTraversal(true, settings, renderer);
		changed |= drawHitCache(settings);
		changed |= ImGui::Checkbox("Sky Bounce Cache", &settings.ray_tracing.sky_bounce_cache);
		break;
	case kSky:
		changed |= ImGui::Checkbox("Diffuse Sky HDR", &diffuse.sky_visibility);
		drawSkyIntensity(scene);
		changed |= ImGui::DragFloat("Min trace distance", &diffuse.sky_trace_distance, 1.f,
			render::kMinSkyTraceDistance, render::kMaxSkyTraceDistance, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Sky rays cover at least the scene trace distance.");
		ImGui::SeparatorText("Sampling shared with GI");
		changed |= drawDiffuseSampling(renderer, settings);
		break;
	case kGi:
	case kSsgi:
		changed |= drawPassEnabled("Indirect Diffuse", *findPassMapPass(Pass::kGlobalIllumination), settings);
		changed |= drawGiMethodPicker("Mode", renderer, settings);
		drawGiFrameStatus(renderer.getPassFrameStatus(), getConfiguredGiMethod(settings), diffuse.enabled);
		if (!diffuse.software_gi)
		{
			if (diffuse.ssgi) changed |= drawPassSettings(*findPassMapPass(Pass::kSsgi), scene, renderer, settings);
			else ImGui::TextDisabled("Select a GI mode to show its settings.");
			break;
		}
		if (page == kGi)
		{
			ImGui::SeparatorText("Sampling shared with Diffuse Sky");
			changed |= drawDiffuseSampling(renderer, settings);
			changed |= drawBounceCount(settings);
			ImGui::BeginDisabled(!diffuse.enabled);
			changed |= ImGui::Checkbox("Sky Bounce", &diffuse.sky_bounce);
			ImGui::EndDisabled();
			changed |= drawHitCache(settings);
		}
		if (diffuse.ssgi_fallback) changed |= drawHybridDiffuse(settings);
		else if (page == kSsgi) ImGui::TextWrapped("Select SSGI or SSGI + Software GI for screen tracing.");
		break;
	case kSpecular:
		changed |= drawPassEnabled("Software Specular", *findPassMapPass(Pass::kSoftwareSpecular), settings);
		changed |= drawReflectionMode(settings);
		drawReflectionFrameStatus(renderer.getPassFrameStatus(), settings.indirect_specular, Pass::kSoftwareSpecular);
		changed |= drawRayTraceResolution(renderer, settings.indirect_specular.resolution, false);
		changed |= ImGui::Checkbox("Specular anti-aliasing", &settings.indirect_specular.anti_aliasing);
		changed |= drawHitCache(settings);
		break;
	case kSsr:
		changed |= drawPassEnabled("Screen-space reflections", *findPassMapPass(Pass::kSsr), settings);
		changed |= drawReflectionMode(settings);
		drawReflectionFrameStatus(renderer.getPassFrameStatus(), settings.indirect_specular, Pass::kSsr);
		changed |= drawPassSettings(*findPassMapPass(Pass::kSsr), scene, renderer, settings);
		break;
	case kGiBounce:
	case kGiSky:
	case kSpecularBounce:
		ImGui::SeparatorText("GI and reflections");
		changed |= drawBounceCount(settings);
		changed |= drawSkyBounces(settings);
		if (!usesDxr(renderer)) changed |= drawRayCompaction(settings);
		changed |= drawHitCache(settings);
		drawSkyIntensity(scene);
		if (page == kSpecularBounce)
			ImGui::TextWrapped("Reflections always merge available sky light. The sky cache is shared.");
		break;
	case kGiSun:
	case kSpecularSun:
	case kGiPoint:
	case kSpecularPoint:
	{
		const bool sun = page == kGiSun || page == kSpecularSun;
		ImGui::SeparatorText("Shared visibility");
		if (sun) changed |= drawPassEnabled("Directional shadows", *findPassMapPass(Pass::kDirectionalShadows), settings);
		changed |= drawShadowTraversal(sun, settings, renderer);
		changed |= drawHitCache(settings);
		break;
	}
	case kCount: break;
	}
	return changed;
}


bool drawTraceDenoiser(TracePage page, RenderPassSettings& settings)
{
	using enum TracePage;
	auto& diffuse = settings.indirect_diffuse;
	if (page == kSky)
	{
		bool changed = ImGui::Checkbox("NRD RELAX sky irradiance", &diffuse.sky_nrd_relax);
		if (diffuse.sky_nrd_relax) changed |= drawFilter(Pass::kDeferredLighting, settings);
		return changed;
	}
	if (page == kGeometry || page == kTraversal || page == kSsr)
	{
		ImGui::TextWrapped(page == kSsr ? "SSR supplies screen hits. Software Specular filters its own contribution." :
			"Shared traversal produces hit buffers. Select a lighting stage for denoising.");
		return false;
	}
	if (page >= kSpecular && page <= kSpecularPoint)
	{
		ImGui::TextDisabled("Shared by Software Specular stages");
		return drawFilter(Pass::kSoftwareSpecular, settings);
	}
	if (!diffuse.software_gi)
	{
		if (diffuse.ssgi && (page == kGi || page == kSsgi))
		{
			ImGui::TextDisabled("SSGI");
			return ImGui::Checkbox("Temporal accumulation", &diffuse.ssgi_temporal);
		}
		ImGui::TextDisabled("Software GI is inactive.");
		return false;
	}
	if (page == kSsgi && !diffuse.usesScreenReuse())
	{
		ImGui::TextWrapped("Select SSGI or enable screen reuse to configure the filter for screen hits.");
		return false;
	}
	ImGui::TextDisabled("Shared by Software GI stages");
	bool changed = drawGiDenoiser(settings);
	changed |= drawFilter(Pass::kGlobalIllumination, settings);
	return changed;
}


static bool drawGlobalIlluminationSettings(scene::Scene& scene, render::IRenderer& renderer, RenderPassSettings& settings)
{
	const GiMethod mode = getConfiguredGiMethod(settings);
	switch (mode)
	{
	case GiMethod::kSsgi: return drawPassSettings(*findPassMapPass(Pass::kSsgi), scene, renderer, settings);
	case GiMethod::kSoftwarePixels:
	case GiMethod::kSsgiWithSoftwareGi: return drawSoftwareGiSettings(renderer, settings);
	case GiMethod::kNone:
		ImGui::TextDisabled("Select a GI mode to show its settings.");
		return false;
	}

	return false;
}


static void drawGiPreview(render::IRenderer& renderer, const RenderPassSettings& settings)
{
	struct Preview
	{
		DebugView view;
		const char* label;
		PassMask passes = 0;
	};
	static constexpr Preview kPreviews[] = {
		{ DebugView::kFinal, "Final" },
		{ DebugView::kDiffuseSkyRaw, "Diffuse Sky Raw" },
		{ DebugView::kDiffuseSkyHdr, "Diffuse Sky HDR" },
		{ DebugView::kDiffuseIblOnly, "Diffuse IBL Only" },
		{ DebugView::kSoftwareGiRaw, "Software GI Raw", passMask(Pass::kSoftwareGi) },
		{ DebugView::kIndirectOnly, "Indirect Only" },
		{ DebugView::kSsgiRaw, "SSGI Raw", passMask(Pass::kSsgi) },
		{ DebugView::kSoftwareGiSkyBounce, "Sky Bounce Only", passMask(Pass::kSoftwareGi) },
	};
	const DebugView current = renderer.getRenderSettings().debug_view;
	const auto selected = std::ranges::find(kPreviews, current, &Preview::view);
	const bool resource_preview = renderer.getPassResourcePreview() != Resource::kNone;
	const char* label = resource_preview ? "Render Graph resource" : (selected != std::end(kPreviews) ? selected->label : "Other debug view");
	if (!ImGui::BeginCombo("Debug View", label))
	{
		return;
	}

	const GiMethod method = getConfiguredGiMethod(settings);
	const PassMask passes = getGiMethodPasses(method);
	for (const Preview& option : kPreviews)
	{
		if (unavailableView(option.view, settings.indirect_diffuse) || (option.passes != 0 && (option.passes & passes) == 0))
		{
			continue;
		}
		const bool active = option.view == current && !resource_preview;
		if (ImGui::Selectable(option.label, active))
		{
			renderer.setDebugView(option.view);
		}
		if (active)
		{
			ImGui::SetItemDefaultFocus();
		}
	}
	ImGui::EndCombo();
}


static bool drawAmbientOcclusionSettings(AoMethod method, RenderPassSettings& settings)
{
	bool changed = false;
	if (method == AoMethod::kXeGtao)
	{
		int quality = static_cast<int>(settings.ambient_occlusion.xegtao_quality);
		if (ImGui::Combo("Quality", &quality, "Low\0Medium\0High\0Ultra\0"))
		{
			settings.ambient_occlusion.xegtao_quality = static_cast<uint32_t>(quality);
			changed = true;
		}
		changed |= ImGui::SliderFloat("Radius (m)", &settings.ambient_occlusion.xegtao_radius, 0.05f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		int denoise = static_cast<int>(settings.ambient_occlusion.xegtao_denoise);
		if (ImGui::Combo("Denoise", &denoise, "Off\0Sharp\0Medium\0Soft\0NVIDIA NRD (RELAX)\0"))
		{
			settings.ambient_occlusion.xegtao_denoise = static_cast<render::EXeGtaoDenoise>(denoise);
			changed = true;
		}
		ImGui::SetItemTooltip("NRD RELAX filters across frames and uses Soft if unavailable.");
		if (ImGui::CollapsingHeader("Advanced"))
		{
			auto& tuning = settings.ambient_occlusion.xegtao_tuning;
			constexpr auto kClamp = ImGuiSliderFlags_AlwaysClamp;
			changed |= ImGui::SliderFloat("Final Power", &tuning.final_power, 0.5f, 5.0f, "%.2f", kClamp);
			ImGui::SetItemTooltip("Higher power darkens partially occluded areas.");
			changed |= ImGui::SliderFloat("Falloff Range", &tuning.falloff_range, 0.01f, 1.0f, "%.3f", kClamp);
			ImGui::SetItemTooltip("Fraction of the effective radius over which distant samples lose weight.");
			changed |= ImGui::SliderFloat("Thin Occluder Compensation", &tuning.thin_occluder_compensation, 0.0f, 0.7f, "%.2f", kClamp);
			ImGui::SetItemTooltip("Reduces the contribution of samples with a large view-depth separation.");
			changed |= ImGui::SliderFloat("Radius Multiplier", &tuning.radius_multiplier, 0.3f, 3.0f, "%.3f", kClamp);
			ImGui::SetItemTooltip("Scales the effective sampling radius used by the horizon and depth prefilter passes.");
			changed |= ImGui::SliderFloat("Sample Distribution Power", &tuning.sample_distribution_power, 1.0f, 3.0f, "%.2f", kClamp);
			ImGui::SetItemTooltip("Higher values place more samples near the receiving pixel.");
			changed |= ImGui::SliderFloat("Depth Mip Sampling Offset", &tuning.depth_mip_sampling_offset, 2.0f, 6.0f, "%.2f", kClamp);
			ImGui::SetItemTooltip("Higher values favor finer depth mip levels for distant samples.");
			if (ImGui::Button("Reset Advanced"))
			{
				tuning = {};
				changed = true;
			}
		}
		return changed;
	}

	constexpr uint32_t kSampleCounts[] = { render::kMinSsaoSampleCount, 16, 24, render::kMaxSsaoSampleCount };
	changed |= drawScreenSpaceNoisePattern(settings.ambient_occlusion.ssao_noise_pattern);
	changed |= drawSampleCount("Sample count", settings.ambient_occlusion.ssao_sample_count, kSampleCounts);
	changed |= ImGui::SliderFloat("Radius (m)", &settings.ambient_occlusion.ssao_radius, 0.05f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	changed |= ImGui::SliderFloat("Power", &settings.ambient_occlusion.ssao_power, 0.5f, 5.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	changed |= ImGui::Checkbox("Blur", &settings.ambient_occlusion.blur);
	return changed;
}


static void drawDebugViewPicker(render::IRenderer& renderer, std::span<const render::DebugRenderViewEntry> views)
{
	const DebugView current = renderer.getRenderSettings().debug_view;
	const bool resource_preview = renderer.getPassResourcePreview() != Resource::kNone;
	const auto active = std::ranges::find(views, current, &render::DebugRenderViewEntry::mode);
	const char* preview = resource_preview ? "Render Graph resource" : (active != views.end() ? active->label : "Other debug view");
	if (ImGui::BeginCombo("Debug View", preview))
	{
		for (const auto& view : views)
		{
			const bool selected = view.mode == current && !resource_preview;
			if (ImGui::Selectable(view.label, selected))
			{
				renderer.setDebugView(view.mode);
			}
			if (selected)
			{
				ImGui::SetItemDefaultFocus();
			}
		}
		ImGui::EndCombo();
	}
}


static void drawAoPreview(render::IRenderer& renderer)
{
	static constexpr render::DebugRenderViewEntry kViews[] = {
		{ "Final", DebugView::kFinal },
		{ "Ambient Occlusion", DebugView::kAmbientOcclusion },
		{ "Diffuse IBL Only", DebugView::kDiffuseIblOnly },
	};
	drawDebugViewPicker(renderer, kViews);
}


static void drawReflectionPreview(render::IRenderer& renderer)
{
	static constexpr render::DebugRenderViewEntry kViews[] = {
		{ "Final", DebugView::kFinal },
		{ "SSR Hits", DebugView::kScreenSpaceReflectionHits },
		{ "SSR Color", DebugView::kScreenSpaceReflectionColor },
		{ "Reflection Sources", DebugView::kReflectionSources },
		{ "Indirect Specular Contribution", DebugView::kSoftwareSpecularContribution },
	};
	drawDebugViewPicker(renderer, kViews);
	if (renderer.getRenderSettings().debug_view == DebugView::kReflectionSources)
	{
		ImGui::TextColored(ImVec4(1.0f, 0.38f, 0.38f, 1.0f), "SSR");
		ImGui::SameLine();
		ImGui::TextColored(ImVec4(0.40f, 1.0f, 0.55f, 1.0f), "Indirect Specular");
		ImGui::SameLine();
		ImGui::TextColored(ImVec4(0.40f, 0.67f, 1.0f, 1.0f), "Specular IBL");
	}
}


void drawGraphSettings(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer,
	bool& advanced_settings, RenderQualityPreferences& preferences)
{
	if (!pass.enabled)
	{
		drawReflectionPreview(renderer);
		return;
	}
	const bool gi_group = pass.pass == Pass::kGlobalIllumination;
	const bool specular_pass = pass.pass == Pass::kSoftwareSpecular;
	const bool ao_pass = pass.pass == Pass::kSsao;
	const bool has_mode = gi_group || ao_pass;
	RenderPassSettings settings = renderer.getRenderSettings().passes;
	bool changed = drawPassEnabled("Enabled", pass, settings);
	ImGui::SameLine();
	if (ImGui::SmallButton("Reset to Defaults"))
	{
		resetRenderPass(settings, pass.pass, scene.getExposureEv());
		preferences.remember(pass.pass, ERenderQuality::kCustom);
		if (ao_pass)
		{
			renderer.setAmbientOcclusion(render::RenderSettings{}.ambient_occlusion);
		}
		else if (pass.pass == Pass::kTaa)
		{
			renderer.setTaaImplementation(render::RenderSettings{}.taa_implementation);
		}
		ImGui::MarkIniSettingsDirty();
		changed = true;
	}
	ImGui::SetItemTooltip("Restore pass defaults. Scene lights and shared ray tracing settings are preserved.");
	if (has_mode)
	{
		const auto& frame = renderer.getPassFrameStatus();
		if (gi_group)
		{
			changed |= drawGiMethodPicker("Mode", renderer, settings);
			drawGiFrameStatus(frame, getConfiguredGiMethod(settings), settings.indirect_diffuse.enabled);
			drawGiPreview(renderer, settings);
		}
		else
		{
			drawAoMethodPicker("Mode", renderer);
			const auto state = frame.get(Pass::kSsao);
			const char* active = wasPassScheduled(state) ? getAoMethodLabel(frame.ao_method) : getPassStatusLabel(state);
			drawMethodFrameStatus(state, active, frame.ao_method == renderer.getRenderSettings().ambient_occlusion);
			if (wasPassScheduled(state) && frame.ao_method == AoMethod::kXeGtao &&
				settings.ambient_occlusion.xegtao_denoise == render::EXeGtaoDenoise::kNrdRelax)
			{
				ImGui::TextDisabled("%s", frame.ao_nrd_active ? "NRD RELAX active" : "Soft fallback");
			}
			drawAoPreview(renderer);
		}
	}
	if (specular_pass || pass.pass == Pass::kSsr) drawReflectionPreview(renderer);
	const bool has_quality = gi_group || specular_pass || ao_pass || pass.pass == Pass::kSsr ||
		pass.pass == Pass::kPointShadows || pass.pass == Pass::kDirectionalShadows || pass.pass == Pass::kGBuffer ||
		pass.pass == Pass::kDepthPrepass || pass.pass == Pass::kFxaa || pass.pass == Pass::kPostprocess;
	if (has_quality)
	{
		bool advanced = advanced_settings;
		if (drawProfileButton("Simple", !advanced))
		{
			advanced = false;
		}
		ImGui::SameLine();
		if (drawProfileButton("Advanced", advanced))
		{
			advanced = true;
		}
		if (advanced_settings != advanced)
		{
			advanced_settings = advanced;
			ImGui::MarkIniSettingsDirty();
		}
		ImGui::Spacing();
	}
	if (specular_pass || pass.pass == Pass::kSsr)
	{
		changed |= drawReflectionMode(settings);
		drawReflectionFrameStatus(renderer.getPassFrameStatus(), settings.indirect_specular, pass.pass);
	}
	if (has_quality && !advanced_settings)
	{
		if (gi_group && getConfiguredGiMethod(settings) == GiMethod::kNone)
		{
			ImGui::TextDisabled("Choose a GI method first.");
		}
		else if (pass.pass == Pass::kSsr && settings.indirect_specular.ssr_trace_method != render::ESsgiTraceMethod::kLinear)
		{
			ImGui::TextDisabled("FidelityFX SSSR uses adaptive traversal. See Advanced for trace distance.");
		}
		else
		{
			changed |= drawRenderQuality(renderer, settings, { pass.pass, renderer.getRenderSettings().ambient_occlusion }, preferences);
		}
	}
	else if (gi_group)
	{
		changed |= drawGlobalIlluminationSettings(scene, renderer, settings);
	}
	else if (ao_pass)
	{
		changed |= drawAmbientOcclusionSettings(renderer.getRenderSettings().ambient_occlusion, settings);
	}
	else
	{
		changed |= drawPassSettings(pass, scene, renderer, settings);
	}
	const bool filter_available = (gi_group && settings.indirect_diffuse.software_gi) || specular_pass ||
		(ao_pass && renderer.getRenderSettings().ambient_occlusion == AoMethod::kXeGtao &&
			settings.ambient_occlusion.xegtao_denoise == render::EXeGtaoDenoise::kNrdRelax) ||
		(pass.pass == Pass::kDeferredLighting && settings.indirect_diffuse.sky_visibility && settings.indirect_diffuse.sky_nrd_relax);
	if (filter_available && (!has_quality || advanced_settings) && ImGui::CollapsingHeader("Denoiser settings"))
		changed |= drawFilter(pass.pass, settings);
	if (changed) renderer.setPassSettings(settings);
}


}  // namespace engine
