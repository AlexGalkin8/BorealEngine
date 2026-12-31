#include "../debugmenu.h"
#include "passcontrols.hpp"
#include "passprofile.hpp"
#include "passsettings.hpp"
#include "widgets.hpp"
#include <engine/render/debug/raytracezones.h>
#include <engine/render/imguibackend.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/scene/scene.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>


namespace engine {

namespace {

using enum TracePage;

struct Stage
{
	const char* name;
	const char* query;
	const char* description;
};

constexpr Stage kStages[] = {
	{ "Diffuse Sky HDR", "Closest hit", "Misses sample the HDR sky. Surface hits can feed Software GI without another trace." },
	{ "GI primary", "Closest hit", "Trace diffuse rays from G-buffer surfaces and evaluate lighting at the first hit." },
	{ "GI bounces", "Closest / Any hit", "Continue with diffuse or full BRDF sampling. The last sky segment only needs a blocker." },
	{ "Sky bounce", "Any hit", "Sample the sky from a hit surface. Merged paths use the next bounce instead of a separate query." },
	{ "Sun visibility", "Any hit", "Test sunlight at diffuse hits. Reusing a cascade can avoid a BVH query." },
	{ "Point visibility", "Any hit", "Test the segment between a diffuse hit and the point light." },
	{ "Specular primary", "Closest hit", "Follow reflected rays from the G-buffer. Hybrid mode can resolve screen hits before traversal." },
	{ "Specular bounces", "Closest / Any hit", "Trace lighting at reflected surfaces, including sky visibility on the final segment." },
	{ "Sun visibility", "Any hit", "Test direct sunlight at reflected surfaces. Cascade reuse is shared with GI." },
	{ "Point visibility", "Any hit", "Test the segment between a reflected surface and the point light." },
	{ "BVH geometry", "Shared", "All ray queries share the same scene geometry. Changing its LOD rebuilds the acceleration structure." },
	{ "Traversal", "Shared", "Configure ray pairing, shadow reuse and lighting caches across passes." },
	{ "SSGI", "Screen space", "Trace diffuse paths against screen depth. Hybrid mode sends unresolved rays to Software GI." },
	{ "SSR", "Screen space", "Trace reflections against screen depth. Hybrid mode uses Software Specular for unresolved rays." }
};
static_assert(std::size(kStages) == static_cast<size_t>(kCount));
static_assert(static_cast<size_t>(kGeometry) == render::kRayTraceZones.size());

struct Metrics
{
	uint64_t rays = 0;
	float ms = 0;
	bool measured = false;
	bool counted = false;

	void add(const Metrics& value)
	{
		rays += value.rays;
		ms += value.ms;
		measured |= value.measured;
		counted |= value.counted;
	}
};

struct Row : Metrics
{
	TracePage owner = kCount;
	bool paired = false;
	const char* status = nullptr;
};

struct TraceReport
{
	uint64_t frame = 0;
	std::optional<render::RayTraceStats> stats;
	std::array<Row, std::size(kStages)> rows{};
	Metrics total;

	Row& operator[](TracePage page) { return rows[static_cast<size_t>(page)]; }
	const Row& operator[](TracePage page) const { return rows[static_cast<size_t>(page)]; }
};


#ifdef BOREAL_PROFILING
void readTimes(TraceReport& report, const core::Profiler::Snapshot& snapshot)
{
	for (const auto& [path, timing] : snapshot.gpu)
	{
		const auto leaf = std::string_view(path).substr(path.rfind('/') + 1);
		auto record = [&](TracePage page)
		{
			report[page].ms += timing.statistics.getLatest();
			report[page].measured = true;
		};

		if (leaf == "SSGI screen hits" || leaf == "Screen-space global illumination") record(kSsgi);
		else if (leaf == "Screen-space reflections") record(kSsr);
		else if (leaf.starts_with("RT "))
		{
			for (size_t i = 0; i < render::kRayTraceZones.size(); ++i)
			{
				const bool paired = leaf != render::kRayTraceZones[i];
				if (paired && leaf != render::rayTraceZone(static_cast<render::ERayTraceStage>(i), true)) continue;
				const auto page = static_cast<TracePage>(i);
				record(page);
				// The counters split the two ranges, but the timestamp covers the whole dispatch.
				if (paired)
				{
					const auto secondary = page == kGiSun ? kSpecularSun : page == kGiPoint ? kSpecularPoint : kSpecular;
					report[secondary].owner = page;
				}
				break;
			}
		}
	}
}
#endif


TraceReport collectReport(RayTracingWindow& window, render::IRenderer& renderer, scene::Scene& scene)
{
	TraceReport report;
	auto passes = renderer.getPassFrameStatus();
	if (window.counters)
	{
		renderer.setRayTraceStatsEnabled(true);
		report.stats = renderer.getRayTraceStats();
	}
	report.frame = report.stats ? report.stats->frame : 0;
#ifdef BOREAL_PROFILING
	// Counters and timestamps retire independently. Keep this short queue live even when Render Graph is frozen.
	const auto& gpu = renderer.getPassMapFrameGraph().gpu;
	auto& frames = window.frames;
	if (!gpu) frames.clear();
	else if (frames.empty() || frames.back().gpu != gpu)
	{
		frames.push_back({ gpu, passes, {} });
		if (frames.size() > 8) frames.pop_front();
	}

	for (auto it = frames.rbegin(); it != frames.rend(); ++it)
	{
		if (report.stats && it->gpu->getId() == report.stats->frame) it->stats = report.stats;
		if (report.stats && !it->stats) continue;
		if (const auto* sample = it->gpu->tryRead())
		{
			passes = it->passes;
			report.frame = it->gpu->getId();
			if (window.counters) report.stats = it->stats;
			readTimes(report, *sample);
			break;
		}
	}
#endif

	const auto& settings = renderer.getRenderSettings().passes;
	const auto& diffuse = settings.indirect_diffuse;
	const auto& sun = scene.getDirectionalLight();
	const auto lights = scene.getPointLights();
	const auto light = std::ranges::find_if(lights, [](const auto& p) { return p.enabled && p.intensity > 0 && p.radius > 0; });
	const bool software = wasPassScheduled(passes.get(Pass::kSoftwareGi));

	// A trace can be paired without a timestamp. Only link to a timing owner when one was measured.
	const auto& pairing = passes.ray_pairing;
	report[kSpecular].paired = pairing.primary == render::ERayPairingState::kPaired;
	report[kSpecularSun].paired = pairing.sun == render::ERayPairingState::kPaired;
	report[kSpecularPoint].paired = pairing.point == render::ERayPairingState::kPaired;

	for (size_t i = 0; i < report.rows.size(); ++i)
	{
		const auto page = static_cast<TracePage>(i);
		auto& row = report[page];
		if (report.stats && i < report.stats->stages.size())
		{
			const auto& counts = report.stats->stages[i];
			row.counted = counts.submitted > 0;
			row.rays = counts.valid;
		}
		report.total.add(row);
		if (row.paired || row.owner != kCount) row.status = "Paired";
		else if (row.measured || row.counted || page == kGeometry || page == kTraversal) continue;
		else if (page == kSky)
		{
			if (!diffuse.sky_visibility) row.status = "Disabled";
		}
		else if (page == kGi && software && (report[kSky].measured || report[kSky].counted))
		{
			row.owner = kSky;
			row.status = "Shared";
		}
		else if (page == kSsgi && passes.gi_method == GiMethod::kSsgiWithSoftwareGi) continue;
		else
		{
			const auto pass = page == kSsr ? Pass::kSsr : page == kSsgi ? Pass::kSsgi :
				page >= kSpecular ? Pass::kSoftwareSpecular : Pass::kSoftwareGi;
			if (!wasPassScheduled(passes.get(pass))) row.status = getPassStatusLabel(passes.get(pass));
			else if (page == kGiSky && !diffuse.sky_bounce) row.status = "Disabled";
			else if (page == kGiSky && (diffuse.merge_sky_bounces || diffuse.usesBrdfBounces()))
			{
				row.status = "Merged";
				row.owner = kGiBounce;
			}
			else if (page == kGiSun || page == kSpecularSun)
			{
				if (!sun.enabled || sun.intensity <= 0) row.status = "Sun off";
				else if (!settings.shadows.directional) row.status = "Shadows off";
			}
			else if (page == kGiPoint || page == kSpecularPoint)
			{
				if (light == lights.end()) row.status = "No point light";
				else if (!light->casts_shadows) row.status = "No shadow";
			}
		}
		if (!row.status && report.stats && page < kGeometry) row.status = "Idle";
	}
	return report;
}


void drawStageIcon(ImDrawList& draw, TracePage page, ImVec2 center, ImU32 color)
{
	const float radius = ImGui::GetFontSize() * 0.4f;
	const auto at = [&](float x, float y) { return ImVec2(center.x + radius * x, center.y + radius * y); };
	const auto line = [&](float x, float y, float u, float v) { draw.AddLine(at(x, y), at(u, v), color, 1.4f); };
	switch (page)
	{
	case kSsgi:
	case kSsr:
		draw.AddRect(at(-1, -0.8f), at(1, 0.5f), color, 1.f);
		line(0, 0.5f, 0, 1);
		line(-0.5f, 1, 0.5f, 1);
		break;
	case kGeometry:
		draw.AddRect(at(-1, -1), at(1, 1), color);
		draw.AddRect(at(-0.6f, -0.6f), at(0.2f, 0.2f), color);
		line(0.2f, 0.2f, 1, 1);
		break;
	case kSky:
	case kGiSky:
		draw.AddCircle(at(-0.25f, 0.f), radius * 0.65f, color);
		line(-1, 0.55f, 1, 0.55f);
		line(0.25f, -0.35f, 1, -0.35f);
		break;
	case kGiSun:
	case kSpecularSun:
		draw.AddCircle(center, radius * 0.56f, color);
		for (float sign : { -1.f, 1.f })
		{
			line(sign * 0.76f, 0, sign * 1.15f, 0);
			line(0, sign * 0.76f, 0, sign * 1.15f);
		}
		break;
	case kGiPoint:
	case kSpecularPoint:
		draw.AddCircle(at(0, -0.25f), radius * 0.73f, color);
		line(-0.4f, 0.9f, 0.4f, 0.9f);
		break;
	default:
		line(-1, -0.65f, -0.15f, 0.75f);
		line(-0.15f, 0.75f, 1, -1);
		draw.AddCircleFilled(at(-0.15f, 0.75f), radius * 0.29f, color);
		break;
	}
}


void drawTree(RayTracingWindow& window, const TraceReport& report)
{
	const float em = ImGui::GetFontSize();
	auto* draw = ImGui::GetWindowDrawList();
	const auto mint = ImGui::GetColorU32(kNormalMetricColor);
	const auto muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
	const auto text = ImGui::GetColorU32(ImGuiCol_Text);
	const float width = ImGui::GetContentRegionAvail().x;
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 0, 0 });
	auto row = [&](const char* name, const Metrics& metrics, TracePage page, int group)
	{
		const bool header = page == kCount;
		const bool selected = !header && static_cast<int>(page) == window.child;
		const bool expanded = !(window.collapsed & (1 << group));
		const float height = (header ? 1.8f : 1.65f) * em;
		const auto pos = ImGui::GetCursorScreenPos();
		const auto* status = header ? nullptr : report[page].status;
		const bool paired = !header && report[page].paired;
		const bool inactive = status && !paired && !metrics.measured && !metrics.counted;
		const auto label = selected ? mint : inactive ? muted : text;
		if (header) draw->AddRectFilled(pos, { pos.x + width, pos.y + height }, IM_COL32(33, 49, 64, 255));
		ImGui::PushID(header ? -1 - group : static_cast<int>(page));
		if (ImGui::Selectable("##stage", selected, ImGuiSelectableFlags_NoAutoClosePopups, { width, height }))
		{
			if (header) window.collapsed ^= 1 << group;
			else
			{
				window.child = static_cast<int>(page);
				window.restore_tab = true;
				window.expanded = false;
				window.preview = Resource::kNone;
				if (ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_Popup) ImGui::CloseCurrentPopup();
			}
			ImGui::MarkIniSettingsDirty();
		}
		ImGui::PopID();
		const float center = pos.y + height * 0.5f;
		if (header)
		{
			ImGui::RenderArrow(draw, { pos.x + 0.35f * em, center - 0.38f * em }, muted, expanded ? ImGuiDir_Down : ImGuiDir_Right, 0.75f);
		}
		else
		{
			const float x = pos.x + em * 0.78f;
			draw->AddLine({ x, pos.y }, { x, pos.y + height }, IM_COL32(56, 77, 94, 230));
			draw->AddLine({ x, center }, { x + 0.38f * em, center }, IM_COL32(56, 77, 94, 230));
			drawStageIcon(*draw, page, { x + 1.f * em, center }, selected ? mint : inactive ? muted : IM_COL32(113, 178, 222, 255));
			if (selected) draw->AddRectFilled(pos, { pos.x + 3, pos.y + height }, mint);
		}

		const ImVec2 label_pos{ pos.x + (header ? 1.4f : 2.55f) * em, center - 0.5f * em };
		draw->AddText(label_pos, label, name);
		if (status)
		{
			const float status_x = pos.x + width - 0.5f * em - ImGui::CalcTextSize(status).x;
			if (status_x > label_pos.x + ImGui::CalcTextSize(name).x + 0.5f * em)
				draw->AddText({ status_x, label_pos.y }, paired ? mint : muted, status);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::BeginTooltip();
			ImGui::TextUnformatted(name);
			if (status) ImGui::TextDisabled("%s", status);
			if (!header && report[page].owner != kCount)
				ImGui::Text("Shared GPU time under %s", kStages[static_cast<size_t>(report[page].owner)].name);
			if (metrics.counted) ImGui::Text("Active BVH rays  %llu", static_cast<unsigned long long>(metrics.rays));
			if (metrics.measured) ImGui::Text("GPU  %.3f ms", metrics.ms);
			ImGui::EndTooltip();
		}
	};

	const auto group = [&](int id, const char* name, std::initializer_list<TracePage> pages)
	{
		Metrics total;
		for (const auto page : pages) total.add(report[page]);
		row(name, total, kCount, id);
		if (!(window.collapsed & (1 << id)))
			for (const auto page : pages) row(kStages[static_cast<size_t>(page)].name, report[page], page, id);
	};
	group(0, "Shared", { kGeometry, kTraversal, kSky });
	group(1, "Indirect Diffuse", { kGi, kGiBounce, kGiSky, kGiSun, kGiPoint });
	group(2, "Indirect Specular", { kSpecular, kSpecularBounce, kSpecularSun, kSpecularPoint });
	group(3, "Screen space", { kSsgi, kSsr });
	ImGui::PopStyleVar();
}


void drawStatistics(TracePage page, const TraceReport& report, RayTracingWindow& window, render::IRenderer& renderer)
{
	if (renderer.getRayTracingSelection().active == render::ERayTracingBackend::kUnavailable && page != kSsgi && page != kSsr)
	{
		ImGui::TextWrapped("Ray tracing unavailable. See the startup log.");
		return;
	}
	if (ImGui::Checkbox("Counters", &window.counters)) ImGui::MarkIniSettingsDirty();
	ImGui::SetItemTooltip("Count active BVH rays, hits and misses. Adds GPU work while this window is visible.");
	if (report.frame)
	{
		ImGui::SameLine();
		ImGui::TextDisabled("Frame %llu", static_cast<unsigned long long>(report.frame));
	}
	if (page == kGeometry || page == kTraversal)
	{
		drawBvhStats(renderer, window.sample_traversal);
		return;
	}

	const auto& row = report[page];
	if (row.measured) ImGui::Text("GPU time     %.3f ms", row.ms);
	if (row.measured && report.total.ms > 0) ImGui::Text("Share of measured time     %.1f%%", 100.f * row.ms / report.total.ms);
	if (page == kSsgi || page == kSsr)
	{
		ImGui::TextWrapped("Screen-space hits are resolved against depth. BVH counters only include fallback rays.");
		return;
	}
	if (!row.counted)
	{
		if (!window.counters) ImGui::TextDisabled("Enable Counters to collect ray statistics.");
		else if (!report.stats) ImGui::TextDisabled("Waiting for GPU counters...");
		else ImGui::TextDisabled("No independent ray batch in this frame.");
		return;
	}
	const auto& counts = report.stats->stages[static_cast<size_t>(page)];
	ImGui::SeparatorText("Ray counters");
	if (ImGui::BeginTable("##counts", 2, ImGuiTableFlags_RowBg))
	{
		auto value = [](const char* name, uint32_t count)
		{
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(name);
			ImGui::TableNextColumn();
			ImGui::Text("%u", count);
		};
		value("Submitted slots", counts.submitted);
		value("Active rays", counts.valid);
		value("Hits", counts.hits);
		value("Misses", counts.valid - counts.hits);
		if (page == kGiSun || page == kSpecularSun) value("Resolved by CSM", counts.csm_resolved);
		ImGui::EndTable();
	}
	if (counts.valid) ImGui::Text("Hit rate     %.1f%%", 100.f * counts.hits / counts.valid);
}


void drawTargets(TracePage page, render::IRenderer& renderer, RayTracingWindow& window)
{
	if (page == kGeometry || page == kTraversal) return;
	auto& previews = window.previews;
	ImGui::Separator();
	ImGui::TextUnformatted("Render Targets");
	ImGui::SameLine();
	if (drawProfileButton(window.expanded ? "Back" : "Open preview"))
	{
		window.expanded = !window.expanded;
		if (window.expanded && !previews)
		{
			previews = true;
			ImGui::MarkIniSettingsDirty();
		}
	}
	const auto view = [&](const char* label, DebugView id)
	{
		const auto* missing = unavailableView(id, renderer.getRenderSettings().passes.indirect_diffuse);
		ImGui::BeginDisabled(missing != nullptr);
		if (drawProfileButton(label, renderer.getPassResourcePreview() == Resource::kNone && renderer.getRenderSettings().debug_view == id))
			renderer.setDebugView(id);
		ImGui::EndDisabled();
		if (missing && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Enable %s first.", missing);
		ImGui::SameLine();
	};
	view("Final", DebugView::kFinal);
	const auto thumbnails = [&](std::initializer_list<Resource> targets)
	{
		if (ImGui::Checkbox("Previews", &previews))
		{
			window.expanded = false;
			ImGui::MarkIniSettingsDirty();
		}
		if (!previews) return;
		renderer.setTargetViewerEnabled(true);
		const float em = ImGui::GetFontSize();
		const float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2.f) / 3.f;
		const float h = w * 9.f / 16.f;
		const auto available = renderer.getTargetPreviews();
		const auto find = [&](Resource id) { return std::ranges::find(available, id, &render::IRenderer::TargetPreview::resource); };
		auto selected = find(window.preview);
		if (selected == available.end() || std::ranges::find(targets, window.preview) == targets.end())
		{
			for (const auto target : targets)
			{
				selected = find(target);
				if (selected != available.end()) break;
			}
		}
		if (selected != available.end())
		{
			window.preview = selected->resource;
			if (window.expanded)
			{
				const float full = ImGui::GetContentRegionAvail().x;
				ImGui::Image(reinterpret_cast<ImTextureID>(selected->image), { full, full * 9.f / 16.f });
			}
		}
		int shown = 0;
		for (const auto target : targets)
		{
			const auto item = find(target);
			if (item == available.end() || !item->image) continue;
			if (shown++) ImGui::SameLine();
			const auto pos = ImGui::GetCursorScreenPos();
			ImGui::PushID(static_cast<int>(target));
			if (ImGui::InvisibleButton("##thumbnail", { w, h + 1.5f * em })) window.preview = target;
			ImGui::PopID();
			const bool active = window.preview == target;
			const bool hover = ImGui::IsItemHovered();
			auto* draw = ImGui::GetWindowDrawList();
			const auto end = ImGui::GetItemRectMax();
			draw->AddRectFilled(pos, end, IM_COL32(30, 43, 55, 255), 3.f);
			draw->AddImage(reinterpret_cast<ImTextureID>(item->image), pos, { end.x, pos.y + h });
			if (hover || active) draw->AddRect(pos, end, ImGui::GetColorU32(kNormalMetricColor), 3.f);
			draw->PushClipRect(pos, end, true);
			draw->AddText({ pos.x + 0.25f * em, pos.y + h + 0.2f * em }, ImGui::GetColorU32(ImGuiCol_Text), item->label);
			draw->PopClipRect();
			if (hover) ImGui::SetTooltip("%s (%s)", item->label, item->name.c_str());
		}
		if (!shown) ImGui::TextDisabled("No preview available for this frame.");
		else if (const auto item = find(window.preview); item != available.end())
		{
			if (drawProfileButton("Show in viewport", renderer.getPassResourcePreview() == window.preview))
				renderer.setPassResourcePreview(window.preview);
			ImGui::SameLine();
			ImGui::TextWrapped("%s", item->name.c_str());
		}
	};

	if (page == kSky)
	{
		view("Raw", DebugView::kDiffuseSkyRaw);
		view("Sky HDR", DebugView::kDiffuseSkyHdr);
		view("IBL", DebugView::kDiffuseIblOnly);
		thumbnails({ Resource::kDiffuseSkyIrradiance, Resource::kGBufferNormal, Resource::kLightingHdr });
	}
	else if (page == kSsgi || (page == kGi && !renderer.getRenderSettings().passes.indirect_diffuse.software_gi))
	{
		const auto& diffuse = renderer.getRenderSettings().passes.indirect_diffuse;
		if (diffuse.usesScreenReuse())
		{
			view("GI Raw", DebugView::kSoftwareGiRaw);
			view("Indirect", DebugView::kIndirectOnly);
			thumbnails({ Resource::kSsgiSource, Resource::kSoftwareGiIndirect });
		}
		else
		{
			view("SSGI Raw", DebugView::kSsgiRaw);
			view("Indirect", DebugView::kIndirectOnly);
			thumbnails({ Resource::kSsgiSource, Resource::kSsgiRaw, Resource::kSsgiIndirect });
		}
	}
	else if (page == kSsr)
	{
		view("Hits", DebugView::kScreenSpaceReflectionHits);
		view("Color", DebugView::kScreenSpaceReflectionColor);
		thumbnails({ Resource::kReflectionHits, Resource::kSpecularResponse, Resource::kSpecularIbl });
	}
	else if (page >= kSpecular)
	{
		view("Specular", DebugView::kSoftwareSpecularContribution);
		view("Sources", DebugView::kReflectionSources);
		thumbnails({ Resource::kSoftwareSpecular, Resource::kReflectionHits, Resource::kSpecularIbl });
	}
	else
	{
		view("Raw", DebugView::kSoftwareGiRaw);
		view("Sky bounce", DebugView::kSoftwareGiSkyBounce);
		view("Indirect", DebugView::kIndirectOnly);
		thumbnails({ Resource::kSoftwareGiIndirect, Resource::kDiffuseSkyIrradiance, Resource::kLightingHdr });
	}
}

}  // namespace


void DebugMenu::drawRayTracing(scene::Scene& scene, render::IRenderer& renderer)
{
	auto& window = ray_tracing_;
	if (!window.isVisible(visible_))
	{
#ifdef BOREAL_PROFILING
		window.frames.clear();
#endif
		return;
	}
	ImGui::PushFont(render::ImGuiBackend::getFontForScale(menu_item_font_));
	const float em = ImGui::GetFontSize();
	const auto size = ImGui::GetMainViewport()->WorkSize;
	ImGui::SetNextWindowSize({ std::min(size.x, 49.f * em), std::min(size.y, 36.f * em) }, ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSizeConstraints({ std::min(size.x, 42.f * em), std::min(size.y, 20.f * em) }, { FLT_MAX, FLT_MAX });
	if (beginPinnableWindow(kRayTracingWindowName, window.open, window.pinned))
	{
		const auto report = collectReport(window, renderer, scene);
		const auto& selection = renderer.getRayTracingSelection();
		ImGui::TextColored(kNormalMetricColor, "%s", render::translateRayTracingBackendToString(selection.active));
		if (ImGui::IsItemHovered())
		{
			const auto& support = render_device_.getInfo().ray_tracing;
			ImGui::BeginTooltip();
			ImGui::Text("Requested: %s", render::translateRayTracingRequestToString(selection.requested));
			if (!support.tier_query_succeeded) ImGui::TextUnformatted("DXR tier query failed");
			else if (!support.dxr_tier) ImGui::TextUnformatted("DXR unsupported");
			else ImGui::Text("DXR tier: %u.%u", support.dxr_tier / 10, support.dxr_tier % 10);
			if (!support.shader_model_query_succeeded) ImGui::TextUnformatted("Shader Model query failed");
			else ImGui::Text("Shader Model 6.6: %s", support.shader_model_6_6 ? "Yes" : "No");
			if (support.dxr_tier >= 11) ImGui::Text("Build interfaces: %s", support.build_interfaces ? "Available" : "Unavailable");
			if (!selection.dxr_failure.empty()) ImGui::TextUnformatted(selection.dxr_failure.c_str());
			ImGui::EndTooltip();
		}
		ImGui::SameLine();
		ImGui::TextUnformatted(active_scene_name_.c_str());
		ImGui::Separator();

		const float width = ImGui::GetContentRegionAvail().x;
		const bool narrow = width < em * 40.f;
		if (window.child < 0 || window.child >= static_cast<int>(kCount)) window.child = 0;
		if (narrow) ImGui::SetNextItemWidth(-1.f);
		if (!narrow || ImGui::BeginCombo("##stages", kStages[window.child].name, ImGuiComboFlags_HeightLargest))
		{
			if (narrow) drawTree(window, report);
			else
			{
				if (ImGui::BeginChild("##tree", { std::max(width * 0.35f, em * 16.f), 0 })) drawTree(window, report);
				ImGui::EndChild();
				ImGui::SameLine();
			}
			if (narrow) ImGui::EndCombo();
		}

		const auto page = static_cast<TracePage>(window.child);
		const auto& stage = kStages[window.child];
		const auto& row = report[page];
		ImGui::PushID(window.child);
		if (ImGui::BeginChild("##details", {}, ImGuiChildFlags_Borders))
		{
			if (ImGui::IsWindowAppearing()) ImGui::SetScrollY(0.f);
			ImGui::TextColored(kNormalMetricColor, "%s", stage.name);
			ImGui::SameLine();
			ImGui::TextDisabled("%s", stage.query);
			ImGui::TextWrapped("%s", stage.description);
			if (row.owner != kCount)
			{
				ImGui::TextDisabled("%s with", row.status);
				ImGui::SameLine();
				if (drawProfileButton(kStages[static_cast<size_t>(row.owner)].name))
				{
					window.expanded = false;
					window.child = static_cast<int>(row.owner);
					window.restore_tab = true;
					window.collapsed &= ~(1 << (row.owner == kSky ? 0 : 1));
					ImGui::MarkIniSettingsDirty();
				}
			}
			else if (row.status) ImGui::TextColored(row.paired ? kNormalMetricColor : kElevatedMetricColor, "%s", row.status);

			ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.49f);
			auto settings = renderer.getRenderSettings().passes;
			bool changed = false;
			if (!window.expanded && ImGui::BeginTabBar("##trace"))
			{
				if (window.beginTab("Settings"))
				{
					ImGui::PushID(static_cast<int>(page));
					changed = drawTraceSettings(page, scene, renderer, settings);
					const bool sun = page == kGiSun || page == kSpecularSun;
					if (sun || page == kGiPoint || page == kSpecularPoint)
					{
						const char* title = sun ? "Directional light" : "Point lights";
						if (drawProfileButton(title))
						{
							auto& light = sun ? directional_light_ : point_lights_;
							light.open = true;
							light.pinned |= !visible_;
							ImGui::SetWindowCollapsed(title, false);
							ImGui::SetWindowFocus(title);
							ImGui::MarkIniSettingsDirty();
						}
					}
					ImGui::PopID();
					ImGui::EndTabItem();
				}
				if (window.beginTab("Statistics"))
				{
					drawStatistics(page, report, window, renderer);
					ImGui::EndTabItem();
				}
				if (window.beginTab("Denoiser"))
				{
					changed = drawTraceDenoiser(page, settings);
					ImGui::EndTabItem();
				}
				ImGui::EndTabBar();
			}
			ImGui::PopItemWidth();
			if (changed) renderer.setPassSettings(settings);
			drawTargets(page, renderer, window);
		}
		ImGui::EndChild();
		ImGui::PopID();
	}
	ImGui::End();
	ImGui::PopFont();
	window.pinned &= window.open;
}

}  // namespace engine
