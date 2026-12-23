#include "passsettings.hpp"
#include "graphinspection.hpp"
#include "passcontrols.hpp"
#include "passprofile.hpp"
#include "widgets.hpp"
#include <engine/scene/scene.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cstdio>
#include <span>


namespace engine {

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


bool drawRenderQuality(RenderPassSettings& settings, RenderQualityScope scope, RenderQualityPreferences& preferences)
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
			ImGui::Text("Diffuse  %s  |  %u spp  |  %u bounces", getRayTraceResolutionLabel(settings.indirect_diffuse.resolution),
				settings.indirect_diffuse.rays_per_pixel, settings.indirect_diffuse.bounces);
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


static bool drawSharedRayTracingSettings(RenderPassSettings& settings, bool allow_pairing)
{
	ImGui::SeparatorText("Shared ray tracing");
	bool changed = ImGui::SmallButton("Reset shared tracing");
	if (changed)
	{
		settings.ray_tracing = {};
	}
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
	int compaction = static_cast<int>(settings.ray_tracing.compaction);
	if (ImGui::Combo("Ray Compaction", &compaction, "Off\0Any Hit\0"))
	{
		settings.ray_tracing.compaction = static_cast<render::ERayCompactionMode>(compaction);
		changed = true;
	}
	ImGui::SetItemTooltip("Pack active Any Hit rays before traversal and restore hit order. Primary sorting packs its own rays.");
	int sorting = static_cast<int>(settings.ray_tracing.sorting);
	if (ImGui::Combo("Primary Ray Sorting", &sorting, "Off\0Origin + Direction\0"))
	{
		settings.ray_tracing.sorting = static_cast<render::ERaySortingMode>(sorting);
		changed = true;
	}
	ImGui::SetItemTooltip("Group active diffuse and specular primary rays into coherent buckets before traversal, then restore hit order.");
	changed |= ImGui::Checkbox("Reuse Sun CSM", &settings.ray_tracing.sun_csm);
	ImGui::SetItemTooltip("Reuse confirmed CSM blockers at diffuse and specular hits. Trace clear, uncovered, or ambiguous samples.");
	if (allow_pairing)
	{
		changed |= ImGui::Checkbox("Pair GI and Specular Closest Hits", &settings.ray_tracing.pair_gi_specular_primary_rays);
		ImGui::SetItemTooltip("Batch diffuse and specular closest hits in one Radeon Rays dispatch. Requires a larger traversal scratch buffer.");
		changed |= ImGui::Checkbox("Pair GI and Specular Shadows", &settings.ray_tracing.pair_gi_specular_shadows);
		ImGui::SetItemTooltip("Pair primary rays and eligible shadows. Skips shadows with hit caching or reprojection. Sun needs CSM reuse off.");
	}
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
			ImGui::SetItemTooltip("Shows the visible sky contribution before scene intensity and material response.");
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
		int reflection_mode = settings.indirect_specular.ssr ? 1 : 0;
		if (ImGui::Combo("Reflection mode", &reflection_mode, "Software Specular\0SSR + Software Specular\0"))
		{
			settings.indirect_specular.ssr = reflection_mode == 1;
			settings.indirect_specular.ssr_fallback = true;
			changed = true;
		}
		ImGui::SetItemTooltip("Hybrid mode reuses SSR hits with at least 95%% confidence and traces the remaining reflections.");
		changed |= drawRayTracingGeometryLod(settings);
		changed |= drawRayTraceResolution(renderer, settings.indirect_specular.resolution, false);
		changed |= drawSharedRayTracingSettings(settings, true);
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


static bool drawSoftwareGiSettings(render::IRenderer& renderer, RenderPassSettings& settings)
{
	bool changed = drawRayTracingGeometryLod(settings);

	changed |= drawRayTraceResolution(renderer, settings.indirect_diffuse.resolution, true);
	changed |= ImGui::SliderScalar("Rays per Pixel", ImGuiDataType_U32, &settings.indirect_diffuse.rays_per_pixel,
		&render::kSoftwareGiMinRaysPerPixel, &render::kSoftwareGiMaxRaysPerPixel, "%u", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SetItemTooltip("Diffuse rays per trace pixel per frame, shared by Software GI and Radeon Rays HDR sky.");
	changed |= ImGui::SliderScalar("Diffuse Bounces", ImGuiDataType_U32, &settings.indirect_diffuse.bounces,
		&render::kSoftwareGiMinDiffuseBounces, &render::kSoftwareGiMaxDiffuseBounces, "%u", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SetItemTooltip("Maximum diffuse surface hits. The merged path also samples the environment after the last hit.");
	if (settings.indirect_diffuse.ssgi_fallback)
	{
		changed |= drawSsgiTraceMethod(settings);
		changed |= ImGui::DragFloat("Screen trace distance", &settings.indirect_diffuse.ssgi_max_trace_distance, 0.1f,
			render::kMinSsgiTraceDistance, render::getSsgiMaxTraceDistance(settings.indirect_diffuse.ssgi_trace_method),
				"%.1f m", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Screen-space range before falling back to Radeon Rays for the same ray.");
		changed |= ImGui::Checkbox("Reuse confirmed screen hits", &settings.indirect_diffuse.reproject_hits);
		ImGui::SetItemTooltip("Projects BVH hits onto the G-buffer to reuse visible surface lighting and skip secondary rays.");
		if (settings.indirect_diffuse.bounces != 1 || !settings.indirect_diffuse.sky_bounce)
		{
			ImGui::TextDisabled("Screen reuse requires one diffuse bounce and Sky Bounce.");
		}
	}
	int denoiser = static_cast<int>(settings.indirect_diffuse.denoiser);
	if (ImGui::Combo("Denoiser", &denoiser, "Temporal + Bilateral\0NVIDIA NRD (REBLUR)\0NVIDIA NRD (RELAX)\0"))
	{
		settings.indirect_diffuse.denoiser = static_cast<render::ESoftwareGiDenoiser>(denoiser);
		changed = true;
	}
	ImGui::SetItemTooltip("NRD requires the optional SDK runtime. The built-in filter is used if NRD is unavailable.");
	changed |= drawSharedRayTracingSettings(settings, true);
	ImGui::SeparatorText("Diffuse sky");
	changed |= ImGui::Checkbox("Sky Bounce", &settings.indirect_diffuse.sky_bounce);
	ImGui::SetItemTooltip("Include reflected HDR environment lighting at diffuse hits.");
	changed |= ImGui::Checkbox("Merge Sky with Diffuse Bounces", &settings.indirect_diffuse.merge_sky_bounces);
	ImGui::SetItemTooltip("Use the next closest-hit ray to sample either the sky or another surface. Changes reset diffuse GI history.");
	changed |= ImGui::Checkbox("Sky Bounce Cache", &settings.ray_tracing.sky_bounce_cache);
	ImGui::SetItemTooltip("Reuse same-frame sky irradiance at terminal or separate diffuse bounces. Sharp reflections retain individual rays.");
	changed |= ImGui::Checkbox("Shared hit lighting cache", &settings.ray_tracing.hit_lighting_cache);
	ImGui::SetItemTooltip("Reuse diffuse radiance for sufficiently wide reflection footprints "
				"(one diffuse bounce). Sharp reflections trace normally.");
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
		if ((option.passes != 0 && (option.passes & passes) == 0) ||
			(option.view == DebugView::kSoftwareGiSkyBounce && !isSoftwarePixelGi(method)))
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
			changed |= drawRenderQuality(settings, { pass.pass, renderer.getRenderSettings().ambient_occlusion }, preferences);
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
	if (changed) renderer.setPassSettings(settings);
}


void drawPassWindow(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer, bool& is_open, bool& pinned,
	bool& advanced_settings, RenderQualityPreferences& preferences
#ifdef BOREAL_PROFILING
	, const core::Profiler::Snapshot& timings, bool detailed_timings_enabled, const PassMapFrameSnapshot* frozen
#endif
)
{
	const bool gi_group = pass.pass == Pass::kGlobalIllumination;
	const bool specular_pass = pass.pass == Pass::kSoftwareSpecular;
	const bool ao_pass = pass.pass == Pass::kSsao;
	const bool has_mode = gi_group || ao_pass;
	ImGui::SetNextWindowSize(ImVec2(480.0f, has_mode ? 510.0f : 360.0f), ImGuiCond_FirstUseEver);
	if (beginPinnableWindow(pass.name, is_open, pinned))
	{
		if (!pass.enabled)
		{
			drawReflectionPreview(renderer);
#ifdef BOREAL_PROFILING
			if (ImGui::CollapsingHeader("Shaders"))
			{
				const auto& graph = frozen ? frozen->graph : renderer.getPassMapFrameGraph();
				drawGraphShaders(graph.recording, &pass, graph.settings, frozen ? frozen->statuses : renderer.getPassFrameStatus());
			}
			drawPassProfile(pass, renderer, timings, detailed_timings_enabled, frozen);
#else
			ImGui::TextDisabled("GPU profiling is unavailable in this build.");
#endif
			ImGui::End();
			return;
		}
		if (ImGui::BeginTabBar("Pass sections"))
		{
			if (ImGui::BeginTabItem("Settings"))
			{
				drawGraphSettings(pass, scene, renderer, advanced_settings, preferences);
				ImGui::EndTabItem();
			}
#ifdef BOREAL_PROFILING
			if (ImGui::BeginTabItem("Shaders"))
			{
				const auto& graph = frozen ? frozen->graph : renderer.getPassMapFrameGraph();
				ImGui::TextDisabled("Bound shaders  |  Frame #%llu", static_cast<unsigned long long>(graph.frame_id));
				drawGraphShaders(graph.recording, &pass, graph.settings, frozen ? frozen->statuses : renderer.getPassFrameStatus());
				ImGui::EndTabItem();
			}
			if (ImGui::BeginTabItem("Profile"))
			{
				drawPassProfile(pass, renderer, timings, detailed_timings_enabled, frozen);
				ImGui::EndTabItem();
			}
#endif
			if ((gi_group || specular_pass) && ImGui::BeginTabItem("BVH"))
			{
				drawBvhStats(renderer);
				ImGui::EndTabItem();
			}
			if (gi_group && ImGui::BeginTabItem("Rays"))
			{
				drawGiRayStats(renderer);
				ImGui::EndTabItem();
			}
			ImGui::EndTabBar();
		}
	}
	ImGui::End();
}

}  // namespace engine
