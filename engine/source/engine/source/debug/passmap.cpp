#include "passmap.hpp"
#include "passcontrols.hpp"
#include "passprofile.hpp"
#include "widgets.hpp"
#include <engine/render/imguibackend.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/interface/gpuresourcemanager.h>
#include <unordered_map>
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <type_traits>
#include <vector>


namespace engine {

static constexpr ImVec4 kPassMapLowGpuLoadColor(0.40f, 0.67f, 0.98f, 1.0f);


struct PassMapNode
{
	Pass pass;
	int column;
	int row;
	const char* label = nullptr;
	EPassMapTab linked_tab = EPassMapTab::kNone;
};


struct PassMapResourceEntry
{
	const char* name;
	std::optional<DebugView> view;
	bool buffer = false;
};

static constexpr PassMapResourceEntry kPassMapResources[] = {
	{ "", std::nullopt },
	{ "Visible instance indices", std::nullopt, true },
	{ "Indirect draw arguments", std::nullopt, true },
	{ "Opaque draw indices", std::nullopt, true },
	{ "Scene depth", std::nullopt },
	{ "G-buffer albedo", DebugView::kAlbedo },
	{ "G-buffer world normals", DebugView::kWorldNormal },
	{ "G-buffer roughness / metallic", DebugView::kRoughness },
	{ "G-buffer motion vectors", DebugView::kMotionVectors },
	{ "CSM visibility", DebugView::kShadowVisibility },
	{ "Point shadow depth (first light)", std::nullopt },
	{ "Ambient occlusion", DebugView::kAmbientOcclusion },
	{ "Point light tile masks", std::nullopt, true },
	{ "SSGI source lighting", std::nullopt },
	{ "Scene lighting HDR", DebugView::kLightingHDR },
	{ "SSGI filtered lighting", std::nullopt },
	{ "SSGI raw", DebugView::kSsgiRaw },
	{ "Indirect Diffuse (surface lighting)", std::nullopt },
	{ "SSR hits", DebugView::kScreenSpaceReflectionHits },
	{ "Indirect Specular (traced radiance)", std::nullopt },
	{ "Specular IBL", std::nullopt },
	{ "Specular BRDF response", std::nullopt },
	{ "Opaque HDR (reflection composite)", std::nullopt },
	{ "Reflection source weights", DebugView::kReflectionSources },
	{ "Indirect Specular contribution after blending", DebugView::kSoftwareSpecularContribution },
	{ "Postprocess HDR input", std::nullopt },
	{ "TAA resolve", std::nullopt },
	{ "Auto exposure (EV)", std::nullopt },
	{ "Tone-mapped color", std::nullopt },
	{ "Diffuse Sky HDR", std::nullopt },
};

static_assert(std::size(kPassMapResources) == render::kPassMapResourceCount);


struct PassMapLink
{
	uint32_t getId() const
	{
		return 1u + static_cast<uint32_t>(source) * static_cast<uint32_t>(render::kRenderPassCount) + static_cast<uint32_t>(target);
	}

	Pass source;
	Pass target;
	std::vector<Resource> resources;
	bool overview = false;
	bool direct = false;
	bool upstream = false;
	bool downstream = false;
};


static constexpr const char* kFrameMapColumns[] = { "Geometry", "Lighting inputs", "Lighting", "Indirect light", "Reflections", "Composition" };
static constexpr PassMapNode kFrameMapNodes[] = {
	{ Pass::kGpuMeshCulling, 0, 0 },
	{ Pass::kGpuSorting, 0, 1 },
	{ Pass::kDepthPrepass, 0, 2 },
	{ Pass::kGBuffer, 0, 4 },
	{ Pass::kDirectionalShadows, 1, 0 },
	{ Pass::kPointShadows, 1, 1 },
	{ Pass::kSsao, 1, 2 },
	{ Pass::kPointLightCulling, 1, 3 },
	{ Pass::kDeferredLighting, 2, 4 },
	{ Pass::kGlobalIllumination, 3, 0 },
	{ Pass::kSsgi, 3, 2 },
	{ Pass::kSoftwareGi, 3, 3 },
	{ Pass::kSky, 5, 4 },
	{ Pass::kSsr, 4, 5, "SSR" },
	{ Pass::kSoftwareSpecular, 4, 6 },
	{ Pass::kReflectionComposite, 5, 6 },
	{ Pass::kForwardTranslucency, 5, 7, "Translucency" },
	{ Pass::kPostprocess, 5, 8, "Postprocess  >", EPassMapTab::kPostprocess },
};
static constexpr unsigned kDeferredLightingInputCount = 6;
static constexpr float kPassMapBypassMargin = 12.0f;

static constexpr const char* kPostprocessMapColumns[] = {
	"Input", "Anti-aliasing (HDR)", "Exposure", "Tone Mapping", "Anti-aliasing (LDR)",
};
static constexpr PassMapNode kPostprocessMapNodes[] = {
	{ Pass::kPostprocess, 0, 1, "<  Frame HDR", EPassMapTab::kFrame },
	{ Pass::kTaa, 1, 0 },
	{ Pass::kExposure, 2, 2 },
	{ Pass::kToneMapping, 3, 1 },
	{ Pass::kFxaa, 4, 1 },
};


struct PassMapDependencies
{
	PassMask upstream = 0;
	PassMask downstream = 0;

	bool operator==(const PassMapDependencies&) const = default;
};


static PassMapDependencies getPassMapDependencies(std::span<const render::PassMapConnection> connections, Pass pass, EPassMapDependencyMode mode)
{
	if (pass == Pass::kCount)
	{
		return {};
	}
	const PassMask selected = pass == Pass::kGlobalIllumination ? passMask(pass) | kGiPasses : passMask(pass);
	PassMapDependencies chain{
		mode == EPassMapDependencyMode::kDownstream ? 0u : selected,
		mode == EPassMapDependencyMode::kUpstream ? 0u : selected
	};
	PassMapDependencies previous;
	do
	{
		previous = chain;
		for (const render::PassMapConnection& edge : connections)
		{
			if ((chain.upstream & passMask(edge.target)) != 0)
			{
				chain.upstream |= passMask(edge.source);
			}
			if ((chain.downstream & passMask(edge.source)) != 0)
			{
				chain.downstream |= passMask(edge.target);
			}
		}
	}
	while (chain != previous);
	return chain;
}


static bool isPassMapOverviewConnection(const render::PassMapConnection& edge, bool gbuffer_reads_prepass)
{
	if (edge.target == Pass::kPostprocess)
	{
		return true;
	}
	switch (edge.resource)
	{
	case Resource::kOpaqueDrawIndices: return edge.target == Pass::kDepthPrepass || !gbuffer_reads_prepass;
	case Resource::kDepth: return edge.target == Pass::kGBuffer;
	case Resource::kGBufferAlbedo: return edge.target == Pass::kDeferredLighting || edge.target == Pass::kSoftwareGi;
	case Resource::kDrawArguments:
	case Resource::kGBufferNormal:
	case Resource::kGBufferMaterial:
	case Resource::kGBufferMotion:
	case Resource::kSpecularIbl:
	case Resource::kSpecularResponse: return false;
	default: return true;
	}
}


static std::vector<PassMapLink> getPassMapLinks(std::span<const render::PassMapConnection> connections, EPassMapTab tab,
	const PassMapDependencies& dependencies, Pass focused_pass, PassMask visible_passes, bool gi_expanded)
{
	const bool gbuffer_reads_prepass = std::ranges::any_of(connections, [](const render::PassMapConnection& edge)
	{
		return edge.source == Pass::kDepthPrepass && edge.target == Pass::kGBuffer && edge.resource == Resource::kDepth;
	});
	std::vector<PassMapLink> links;
	for (const render::PassMapConnection& edge : connections)
	{
		Pass source = edge.source;
		Pass target = edge.target;
		if (!gi_expanded)
		{
			if (isGiPass(source))
			{
				source = Pass::kGlobalIllumination;
			}
			if (isGiPass(target))
			{
				target = Pass::kGlobalIllumination;
			}
			if (source == target)
			{
				continue;
			}
		}
		// Use the shared navigation card to route edges across tabs.
		if (tab == EPassMapTab::kFrame)
		{
			if (source >= Pass::kPostprocess)
			{
				continue;
			}
			target = std::min(target, Pass::kPostprocess);
		}
		else
		{
			if (target <= Pass::kPostprocess)
			{
				continue;
			}
			source = std::max(source, Pass::kPostprocess);
		}

		const PassMask endpoints = passMask(source) | passMask(target);
		if ((visible_passes & endpoints) != endpoints)
		{
			continue;
		}
		const auto same_endpoints = [source, target](const PassMapLink& link) { return link.source == source && link.target == target; };
		const auto existing = std::ranges::find_if(links, same_endpoints);
		PassMapLink& link = existing == links.end() ? links.emplace_back(PassMapLink{ source, target, {} }) : *existing;
		if (std::ranges::find(link.resources, edge.resource) == link.resources.end())
		{
			link.resources.push_back(edge.resource);
		}
		const PassMask mask = passMask(edge.source) | passMask(edge.target);
		const bool upstream = (dependencies.upstream & mask) == mask;
		const bool downstream = (dependencies.downstream & mask) == mask;
		link.overview |= isPassMapOverviewConnection(edge, gbuffer_reads_prepass);
		const PassMask focused = focused_pass == Pass::kCount ? 0 :
			(focused_pass == Pass::kGlobalIllumination ? kGiPasses : passMask(focused_pass));
		link.direct |= (upstream && (passMask(edge.target) & focused) != 0) || (downstream && (passMask(edge.source) & focused) != 0);
		link.upstream |= upstream;
		link.downstream |= downstream;
	}
	return links;
}


static unsigned getDeferredInputSlot(Pass source)
{
	// Keep the lighting input slots ordered by source row.
	switch (source)
	{
	case Pass::kDirectionalShadows: return 1;
	case Pass::kPointShadows: return 2;
	case Pass::kSsao: return 3;
	case Pass::kPointLightCulling: return 4;
	case Pass::kGBuffer: return 5;
	case Pass::kDepthPrepass: return 6;
	default: return 0;
	}
}


static bool matchesPassMapStatus(render::ERenderPassStatus status, EPassMapStatusFilter filter)
{
	using State = render::ERenderPassStatus;
	switch (filter)
	{
	case EPassMapStatusFilter::kAll: return true;
	case EPassMapStatusFilter::kExecuted: return wasPassScheduled(status);
	case EPassMapStatusFilter::kSkipped: return status != State::kPending && !wasPassScheduled(status);
	}
	return false;
}


static PassMask getPassMapVisiblePasses(const render::RenderPassFrameStatus& statuses, EPassMapStatusFilter filter)
{
	PassMask visible = 0;
	for (const PassControls& pass : kPasses)
	{
		if (pass.pass != Pass::kPostprocess && matchesPassMapStatus(statuses.get(pass.pass), filter))
		{
			visible |= passMask(pass.pass);
		}
	}
	return visible;
}


static std::optional<float> getPassMapMaxGpuTime(const render::RenderPassFrameStatus& statuses, const PassMapGpuTimings& timings,
	bool show_average)
{
	std::optional<float> maximum;
	for (const PassControls& pass : kPasses)
	{
		const PassMapGpuTiming& timing = timings[static_cast<size_t>(pass.pass)];
		const float milliseconds = getPassMapGpuMilliseconds(timing, show_average);
		if (pass.pass != Pass::kPostprocess && wasPassScheduled(statuses.get(pass.pass)) && hasPassMapGpuTime(timing, milliseconds))
		{
			maximum = std::max(maximum.value_or(0.0f), milliseconds);
		}
	}
	return maximum;
}


static ImVec4 getPassMapGpuLoadColor(float milliseconds, float maximum)
{
	const float load = maximum > 0.0f ? std::clamp(milliseconds / maximum, 0.0f, 1.0f) : 0.0f;
	return load <= 0.5f ? ImLerp(kPassMapLowGpuLoadColor, kElevatedMetricColor, 2.0f * load) :
		ImLerp(kElevatedMetricColor, kCriticalMetricColor, 2.0f * load - 1.0f);
}


static const char* getPassMapTextureFormat(render::ETextureFormat format)
{
	using enum render::ETextureFormat;
	switch (format)
	{
	case kRG8_Unorm: return "RG8_UNORM";
	case kRGBA8_Unorm: return "RGBA8_UNORM";
	case kRGBA8_Unorm_Srgb: return "RGBA8_UNORM_SRGB";
	case kRGBA8_Snorm: return "RGBA8_SNORM";
	case kRG16_Float: return "RG16_FLOAT";
	case kRGBA16_Float: return "RGBA16_FLOAT";
	case kRGBA16_SNorm: return "RGBA16_SNORM";
	case kRG32_Float: return "RG32_FLOAT";
	case kRGB32_Float: return "RGB32_FLOAT";
	case kRGBA32_Float: return "RGBA32_FLOAT";
	case D16_Unorm: return "D16_UNORM";
	case D24_Unorm_S8_Uint: return "D24_UNORM_S8_UINT";
	case D32_Float: return "D32_FLOAT";
	case kR32_Float: return "R32_FLOAT";
	case kR32_Uint: return "R32_UINT";
	default: return "Unknown format";
	}
}


static const PassMapResourceEntry& getPassMapResource(Resource resource)
{
	return kPassMapResources[static_cast<size_t>(resource)];
}


static bool canPreviewPassMapResource(Resource resource, const render::PassMapResourceInfos& infos)
{
	const PassMapResourceEntry& entry = getPassMapResource(resource);
	return !entry.buffer && (entry.view.has_value() || infos[static_cast<size_t>(resource)].isTexture());
}


static void showPassMapResource(render::IRenderer& renderer, Resource resource)
{
	const PassMapResourceEntry& entry = getPassMapResource(resource);
	if (entry.view)
	{
		renderer.setDebugView(*entry.view);
	}
	else
	{
		renderer.setPassResourcePreview(resource);
	}
}


static void drawPassMapResourceInfo(Resource resource, const render::PassMapResourceInfos& infos)
{
	const PassMapResourceEntry& entry = getPassMapResource(resource);
	const render::PassMapResourceInfo& info = infos[static_cast<size_t>(resource)];
	ImGui::TextUnformatted(entry.name);
	if (info.isTexture())
	{
		const char* format = getPassMapTextureFormat(info.format);
		if (info.layers > 1)
		{
			ImGui::TextDisabled("%s  |  %u x %u  |  %u slices", format, info.width, info.height, info.layers);
		}
		else
		{
			ImGui::TextDisabled("%s  |  %u x %u", format, info.width, info.height);
		}
	}
	else if (info.buffer_bytes != 0 && info.buffer_stride != 0)
	{
		ImGui::TextDisabled("%s  |  %zu elements  |  %zu bytes",
			info.indirect_arguments ? "Indexed draw arguments" : "uint32", info.buffer_bytes / info.buffer_stride, info.buffer_bytes);
	}
	else
	{
		ImGui::TextDisabled("No resource in this frame");
	}
}


static constexpr ImVec4 kPassMapReaderColor(0.55f, 0.76f, 0.96f, 1.0f);
static constexpr ImVec4 kPassMapReadWriteColor(0.75f, 0.68f, 0.98f, 1.0f);
static constexpr ImVec4 kPassMapUpstreamColor = kPassMapReaderColor;
static constexpr ImVec4 kPassMapDownstreamColor = kNormalMetricColor;


static std::optional<ImVec4> getPassMapDependencyColor(PassMask passes, const PassMapDependencies& chain)
{
	const bool upstream = (chain.upstream & passes) == passes;
	const bool downstream = (chain.downstream & passes) == passes;
	if (upstream && downstream)
	{
		return kPassMapReadWriteColor;
	}
	if (upstream || downstream)
	{
		return upstream ? kPassMapUpstreamColor : kPassMapDownstreamColor;
	}
	return std::nullopt;
}


static bool isPassMapLinkVisible(const PassMapLink& link, Resource resource)
{
	if (resource != Resource::kNone)
	{
		return std::ranges::find(link.resources, resource) != link.resources.end();
	}
	return link.overview || link.direct;
}


static std::optional<ImVec4> getPassMapLinkColor(const PassMapLink& link, Resource resource)
{
	if (resource != Resource::kNone)
	{
		if (std::ranges::find(link.resources, resource) != link.resources.end())
		{
			return kNormalMetricColor;
		}
		return std::nullopt;
	}
	if (link.upstream && link.downstream)
	{
		return kPassMapReadWriteColor;
	}
	if (link.upstream || link.downstream)
	{
		return link.upstream ? kPassMapUpstreamColor : kPassMapDownstreamColor;
	}
	return std::nullopt;
}


static void drawPassMapAccessList(const char* label, PassMask passes, const ImVec4& color)
{
	ImGui::TextColored(color, "%s", label);
	ImGui::SetItemTooltip("Resource access in the displayed frame.");
	std::string names;
	for (const PassControls& pass : kPasses)
	{
		if ((passes & passMask(pass.pass)) == 0)
		{
			continue;
		}
		if (!names.empty())
		{
			names += ", ";
		}
		names += pass.name;
	}
	if (names.empty())
	{
		ImGui::TextDisabled("None");
	}
	else
	{
		ImGui::TextWrapped("%s", names.c_str());
	}
}


static void drawPassMapFocusControls(PassMapFocus& focus, EPassMapDependencyMode& mode, float width)
{
	const PassControls* pass = findPassMapPass(focus.pass);
	const char* label = pass ? pass->name : (focus.resource != Resource::kNone ? getPassMapResource(focus.resource).name : "Focus");
	ImGui::SetNextItemWidth(width);
	if (ImGui::BeginCombo("##PassMapFocus", label, ImGuiComboFlags_HeightLarge))
	{
		if (focus.isActive() && ImGui::Selectable("Clear focus"))
		{
			focus = {};
		}
		if (focus.pass != Pass::kCount)
		{
			ImGui::SeparatorText("Dependencies");
			for (size_t index = 0; index < std::size(kPassMapDependencyNames); ++index)
			{
				const auto option = static_cast<EPassMapDependencyMode>(index);
				const ImVec4 color = option == EPassMapDependencyMode::kUpstream ? kPassMapUpstreamColor :
					(option == EPassMapDependencyMode::kDownstream ? kPassMapDownstreamColor : ImGui::GetStyleColorVec4(ImGuiCol_Text));
				ImGui::PushStyleColor(ImGuiCol_Text, color);
				if (ImGui::Selectable(kPassMapDependencyNames[index].data(), option == mode))
				{
					mode = option;
					ImGui::MarkIniSettingsDirty();
				}
				ImGui::PopStyleColor();
			}
		}
		ImGui::SeparatorText("Resources");
		for (size_t index = 1; index < std::size(kPassMapResources); ++index)
		{
			const auto resource = static_cast<Resource>(index);
			if (ImGui::Selectable(kPassMapResources[index].name, resource == focus.resource))
			{
				focus.setResource(resource);
			}
		}
		ImGui::EndCombo();
	}
	ImGui::SetItemTooltip("Focus a pass to reveal its inputs and outputs, or focus a resource to show only its connections.");
}


static bool drawPassMapResourceDetails(const render::PassMapResourceInfos& infos, const render::PassMapFrameGraph& graph, Resource resource,
	bool preview_active)
{
	if (resource == Resource::kNone)
	{
		return false;
	}

	const render::PassMapResourceAccess& access = graph.getAccess(resource);
	drawPassMapResourceInfo(resource, infos);
	if (ImGui::BeginTable("Resource access", 2, ImGuiTableFlags_SizingStretchSame))
	{
		ImGui::TableNextColumn();
		drawPassMapAccessList("Written by", access.writers, kNormalMetricColor);
		ImGui::TableNextColumn();
		drawPassMapAccessList("Read by", access.readers, kPassMapReaderColor);
		ImGui::EndTable();
	}
	if (preview_active)
	{
		ImGui::TextDisabled("Right-click here to return to Final");
		return ImGui::IsItemClicked(ImGuiMouseButton_Right);
	}
	return false;
}


static constexpr int kPassMapCurveSegments = 24;

struct PassMapArrow
{
	const PassMapLink* link;
	ImVec2 start;
	ImVec2 end;
	bool vertical;
	std::optional<ImVec4> highlight;
	std::array<ImVec2, 6> path{};
	int point_count = 0;
};


static float getPassMapArrowDistanceSquared(const PassMapArrow& arrow, ImVec2 point)
{
	const auto distance_squared = [point](ImVec2 closest) { return ImLengthSqr(ImVec2(closest.x - point.x, closest.y - point.y)); };
	if (arrow.point_count != 0)
	{
		float nearest = distance_squared(ImLineClosestPoint(arrow.path[0], arrow.path[1], point));
		for (int index = 2; index < arrow.point_count; ++index)
		{
			const ImVec2 closest = ImLineClosestPoint(arrow.path[index - 1], arrow.path[index], point);
			nearest = std::min(nearest, distance_squared(closest));
		}
		return nearest;
	}
	const float midpoint = (arrow.start.x + arrow.end.x) * 0.5f;
	const ImVec2 closest = arrow.vertical ? ImLineClosestPoint(arrow.start, arrow.end, point) :
		ImBezierCubicClosestPoint(arrow.start, ImVec2(midpoint, arrow.start.y), ImVec2(midpoint, arrow.end.y),
			arrow.end, point, kPassMapCurveSegments);
	return distance_squared(closest);
}


static bool isPassMapLinkPreviewActive(const PassMapLink& link, const render::IRenderer& renderer)
{
	const Resource resource_preview = renderer.getPassResourcePreview();
	if (resource_preview != Resource::kNone)
	{
		return std::ranges::find(link.resources, resource_preview) != link.resources.end();
	}
	const DebugView debug_view = renderer.getRenderSettings().debug_view;
	return debug_view != DebugView::kFinal && std::ranges::any_of(link.resources, [debug_view](Resource resource)
	{
		return getPassMapResource(resource).view == debug_view || (resource == Resource::kGBufferMaterial && debug_view == DebugView::kMetallic);
	});
}


static void handlePassMapResourceLinks(std::span<const PassMapArrow> arrows, const PassMapArrow* hovered,
	const render::PassMapResourceInfos& displayed_resources, render::IRenderer& renderer, PassMapFocus& focus, uint32_t& preview_link)
{
	const render::PassMapResourceInfos& live_resources = renderer.getPassMapResourceInfos();
	const auto select_resource = [&](const PassMapLink& link, Resource resource)
	{
		focus.setResource(resource);
		if (canPreviewPassMapResource(resource, live_resources))
		{
			showPassMapResource(renderer, resource);
			preview_link = link.getId();
		}
	};

	for (const PassMapArrow& arrow : arrows)
	{
		ImGui::PushID(static_cast<int>(arrow.link->getId()));
		if (&arrow == hovered)
		{
			const auto& resources = arrow.link->resources;
			const bool active_preview = preview_link == arrow.link->getId() && isPassMapLinkPreviewActive(*arrow.link, renderer);
			if (ImGui::BeginTooltip())
			{
				const PassControls* source = findPassMapPass(arrow.link->source);
				const PassControls* target = findPassMapPass(arrow.link->target);
				if (source && target)
				{
					ImGui::Text("%s -> %s", source->name, target->name);
					ImGui::Separator();
				}
				for (Resource resource : resources)
				{
					drawPassMapResourceInfo(resource, displayed_resources);
				}
				ImGui::Separator();
				const char* hint = "Click to choose a resource";
				if (resources.size() == 1)
				{
					hint = canPreviewPassMapResource(resources.front(), live_resources) ?
						"Click to focus and open Debug View" : "Click to focus resource";
				}
				ImGui::TextDisabled("%s", hint);
				if (active_preview)
				{
					ImGui::TextDisabled("Right-click to return to Final");
				}
				ImGui::EndTooltip();
			}
			if (active_preview && !ImGui::IsAnyItemActive() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
			{
				renderer.setDebugView(DebugView::kFinal);
				preview_link = 0;
			}
			else if (!ImGui::IsAnyItemActive() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
			{
				if (resources.size() == 1)
				{
					select_resource(*arrow.link, resources.front());
				}
				else
				{
					ImGui::OpenPopup("Link resources");
				}
			}
		}
		if (ImGui::BeginPopup("Link resources"))
		{
			for (Resource resource : arrow.link->resources)
			{
				const char* name = resource == Resource::kGBufferMaterial ? "G-buffer roughness" : getPassMapResource(resource).name;
				if (ImGui::MenuItem(name))
				{
					select_resource(*arrow.link, resource);
				}
				if (resource == Resource::kGBufferMaterial && ImGui::MenuItem("G-buffer metallic"))
				{
					focus.setResource(resource);
					renderer.setDebugView(DebugView::kMetallic);
					preview_link = arrow.link->getId();
				}
			}
			ImGui::EndPopup();
		}
		ImGui::PopID();
	}
}


static void drawPassMapLink(ImDrawList& draw_list, const PassMapArrow& arrow, ImU32 color, float scale)
{
	const ImVec2 start = arrow.start;
	const ImVec2 end = arrow.end;
	if (arrow.point_count != 0)
	{
		draw_list.AddPolyline(arrow.path.data(), arrow.point_count, color, ImDrawFlags_None, 1.5f * scale);
		const float incoming_x = arrow.path[arrow.point_count - 2].x;
		const float arrow_base_x = end.x + (incoming_x > end.x ? 5.0f : -5.0f) * scale;
		draw_list.AddTriangleFilled(end, ImVec2(arrow_base_x, end.y - 3.0f * scale), ImVec2(arrow_base_x, end.y + 3.0f * scale), color);
		return;
	}
	if (arrow.vertical)
	{
		draw_list.AddLine(start, end, color, 1.5f * scale);
		draw_list.AddTriangleFilled(end, ImVec2(end.x - 4.0f * scale, end.y - 6.0f * scale),
			ImVec2(end.x + 4.0f * scale, end.y - 6.0f * scale), color);
		return;
	}

	const float midpoint = (start.x + end.x) * 0.5f;
	draw_list.AddBezierCubic(start, ImVec2(midpoint, start.y), ImVec2(midpoint, end.y), end, color, 1.5f * scale, kPassMapCurveSegments);
	draw_list.AddTriangleFilled(end, ImVec2(end.x - 6.0f * scale, end.y - 4.0f * scale),
		ImVec2(end.x - 6.0f * scale, end.y + 4.0f * scale), color);
}


struct PassMapCanvasLayout
{
	float scale = ImGui::GetFontSize() / 13.0f;
	float width = 180.0f * scale;
	float height = 2.0f * ImGui::GetFrameHeight() + ImGui::GetTextLineHeight() + 7.0f * scale;
	float column_stride = width + 36.0f * scale;
	float row_stride = height + 15.0f * scale;
	float header_height = ImGui::GetTextLineHeightWithSpacing() + 8.0f * scale;
	float method_control_height = 0.0f;

	ImVec2 getNodePosition(const PassMapNode& node) const
	{
		float offset = node.row > 0 ? method_control_height : 0.0f;
		if (node.pass == Pass::kPointLightCulling)
		{
			offset += method_control_height;
		}
		return ImVec2(node.column * column_stride, header_height + node.row * row_stride + offset);
	}

	float getNodeHeight(const PassMapNode& node) const
	{
		if (node.linked_tab != EPassMapTab::kNone)
		{
			return 34.0f * scale;
		}
		const bool has_method_picker = node.pass == Pass::kGlobalIllumination || node.pass == Pass::kSsao;
		return height + (has_method_picker ? method_control_height : 0.0f);
	}
};


static void updatePassMapCanvasView(PassMapCanvasView& view, const PassMapCanvasLayout& layout, std::span<const PassMapNode> nodes,
	size_t column_count, const ImVec2& anchor, const ImVec2& canvas_size)
{
	const PassMapCanvasView previous = view;
	if (view.fit_pending)
	{
		const PassMapNode& last = *std::ranges::max_element(nodes, {}, &PassMapNode::row);
		const float graph_width = static_cast<float>(column_count - 1) * layout.column_stride + layout.width + kPassMapBypassMargin * layout.scale;
		const ImVec2 graph_size(graph_width, layout.getNodePosition(last).y + std::max(layout.height, layout.getNodeHeight(last)));
		const float padding = 10.0f * layout.scale;
		const float fit_zoom = std::min((canvas_size.x - 2.0f * padding) / graph_size.x, (canvas_size.y - 2.0f * padding) / graph_size.y);
		view.zoom = std::clamp(fit_zoom, kPassMapMinimumZoom, kPassMapMaximumZoom);
		view.offset_x = (canvas_size.x - graph_size.x * view.zoom) * 0.5f;
		view.offset_y = (canvas_size.y - graph_size.y * view.zoom) * 0.5f;
		view.fit_pending = false;
	}
	const bool hovered = ImGui::IsWindowHovered();
	const ImGuiIO& io = ImGui::GetIO();
	view.dragging &= ImGui::IsMouseDown(ImGuiMouseButton_Middle);
	if (view.dragging)
	{
		view.offset_x += io.MouseDelta.x;
		view.offset_y += io.MouseDelta.y;
	}
	else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
	{
		view.dragging = true;
	}
	else if (hovered && !ImGui::IsAnyItemActive() && io.MouseWheel != 0.0f)
	{
		const float zoom = std::clamp(view.zoom * std::exp2(io.MouseWheel * 0.22f), kPassMapMinimumZoom, kPassMapMaximumZoom);
		const ImVec2 mouse = ImGui::GetMousePos();
		const float x = mouse.x - anchor.x;
		const float y = mouse.y - anchor.y;
		const float ratio = zoom / view.zoom;
		view.offset_x = x - (x - view.offset_x) * ratio;
		view.offset_y = y - (y - view.offset_y) * ratio;
		view.zoom = zoom;
	}
	if (view.dragging)
	{
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
	}
	if (view.zoom != previous.zoom || view.offset_x != previous.offset_x || view.offset_y != previous.offset_y)
	{
		ImGui::MarkIniSettingsDirty();
	}
}


static constexpr ImVec4 kPassMapCanvasBackground(0.058f, 0.071f, 0.082f, 1.0f);
static constexpr ImU32 kPassMapGridColor = IM_COL32(141, 160, 177, 14);


static void drawPassMapGrid(ImDrawList& draw_list, const ImVec2& origin, float scale)
{
	float spacing = 32.0f * scale;
	// Keep the grid readable when zooming out by drawing every other line.
	while (spacing < 18.0f)
	{
		spacing *= 2.0f;
	}

	const ImVec2 minimum = draw_list.GetClipRectMin();
	const ImVec2 maximum = draw_list.GetClipRectMax();
	const auto first_grid_line = [spacing](float edge, float grid_origin)
	{
		const float offset = std::fmod(grid_origin - edge, spacing);
		return edge + (offset < 0.0f ? offset + spacing : offset);
	};
	for (float x = first_grid_line(minimum.x, origin.x); x < maximum.x; x += spacing)
	{
		draw_list.AddLine(ImVec2(x, minimum.y), ImVec2(x, maximum.y), kPassMapGridColor);
	}
	for (float y = first_grid_line(minimum.y, origin.y); y < maximum.y; y += spacing)
	{
		draw_list.AddLine(ImVec2(minimum.x, y), ImVec2(maximum.x, y), kPassMapGridColor);
	}
}


static const PassControls* drawPassMapCanvas(const char* id, std::span<const char* const> columns, std::span<const PassMapNode> nodes,
	std::span<const PassMapLink> links, RenderPassSettings& settings, const render::RenderPassFrameStatus& statuses,
	const render::PassMapResourceInfos& resources, const PassMapGpuTimings& gpu_timings, render::IRenderer& renderer, PassMapFocus& focus,
	const render::PassMapFrameGraph& graph, const PassMapDependencies& dependencies, PassMask visible_passes, std::optional<float> max_gpu_time,
	bool show_average,
	PassMapNavigation& navigation, EPassMapTab tab, ImFont* title_font, bool& changed)
{
	const PassControls* selection = nullptr;
	PassMapCanvasView& view = navigation.getView(tab);
	constexpr ImGuiWindowFlags kCanvasFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	ImGui::PushStyleColor(ImGuiCol_ChildBg, kPassMapCanvasBackground);
	const bool canvas_visible = ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders, kCanvasFlags);
	ImGui::PopStyleColor();
	if (canvas_visible)
	{
		PassMapCanvasLayout layout;
		if (tab == EPassMapTab::kFrame)
		{
			layout.method_control_height = ImGui::GetFrameHeight() + 3.0f * layout.scale;
		}
		const ImVec2 anchor = ImGui::GetCursorScreenPos();
		const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
		updatePassMapCanvasView(view, layout, nodes, columns.size(), anchor, canvas_size);
		const float scale = layout.scale * view.zoom;
		const float width = layout.width * view.zoom;
		const auto node_height = [&](const PassMapNode& node) { return layout.getNodeHeight(node) * view.zoom; };
		const ImVec2 origin(anchor.x + view.offset_x, anchor.y + view.offset_y);
		const auto position = [&](const PassMapNode& node)
		{
			const ImVec2 local = layout.getNodePosition(node);
			return ImVec2(origin.x + local.x * view.zoom, origin.y + local.y * view.zoom);
		};

		const ImGuiStyle& style = ImGui::GetStyle();
		const auto scaled = [&](const ImVec2& value) { return ImVec2(value.x * view.zoom, value.y * view.zoom); };
		std::optional<render::ImGuiFontScope> canvas_font(std::in_place, view.zoom);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, scaled(style.FramePadding));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, scaled(style.ItemSpacing));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, scaled(style.ItemInnerSpacing));

		ImDrawList& draw_list = *ImGui::GetWindowDrawList();
		drawPassMapGrid(draw_list, origin, scale);
		for (size_t index = 0; index < columns.size(); ++index)
		{
			const ImVec2 header(origin.x + static_cast<float>(index) * layout.column_stride * view.zoom, origin.y);
			draw_list.AddText(header, ImGui::GetColorU32(kNormalMetricColor), columns[index]);
		}
		const PassControls* focused_pass = findPassMapPass(focus.pass);
		const render::PassMapResourceAccess* focused_resource = focus.resource == Resource::kNone ? nullptr : &graph.getAccess(focus.resource);
		const bool focus_active = focus.isActive();
		std::vector<PassMapArrow> arrows;
		arrows.reserve(links.size());
		const ImVec2 mouse = ImGui::GetMousePos();
		const bool can_point_at_link = !view.dragging && ImGui::IsWindowHovered() && !std::ranges::any_of(nodes, [&](const PassMapNode& node)
		{
			const ImVec2 top_left = position(node);
			return (visible_passes & passMask(node.pass)) != 0 &&
				ImRect(top_left, ImVec2(top_left.x + width, top_left.y + node_height(node))).Contains(mouse);
		});
		const PassMapArrow* hovered = nullptr;
		float hover_distance_squared = 36.0f * scale * scale;
		for (const PassMapLink& link : links)
		{
			const bool preview = navigation.preview_link == link.getId() && isPassMapLinkPreviewActive(link, renderer);
			const PassMask endpoints = passMask(link.source) | passMask(link.target);
			if ((visible_passes & endpoints) != endpoints || (!preview && !isPassMapLinkVisible(link, focus.resource)))
			{
				continue;
			}
			const auto source = std::ranges::find(nodes, link.source, &PassMapNode::pass);
			const auto target = std::ranges::find(nodes, link.target, &PassMapNode::pass);
			if (source == nodes.end() || target == nodes.end())
			{
				continue;
			}

			const ImVec2 from = position(*source);
			const ImVec2 to = position(*target);
			const bool vertical = source->column == target->column;
			const float source_height = node_height(*source);
			const float target_height = node_height(*target);
			const float column_gap = (layout.column_stride - layout.width) * view.zoom;
			const auto occupies_span = [&](const PassMapNode& node)
			{
				if ((visible_passes & passMask(node.pass)) == 0)
				{
					return false;
				}
				if (vertical)
				{
					return node.column == source->column && source->row < node.row && node.row < target->row;
				}
				return source->column < node.column && node.column < target->column &&
					std::min(source->row, target->row) <= node.row && node.row <= std::max(source->row, target->row);
			};
			const bool bypass_cards = std::ranges::any_of(nodes, occupies_span);
			ImVec2 start = vertical ? ImVec2(from.x + width * 0.5f, from.y + source_height) :
				ImVec2(from.x + width, from.y + source_height * 0.5f);
			ImVec2 end = vertical ? ImVec2(to.x + width * 0.5f, to.y) : ImVec2(to.x, to.y + target_height * 0.5f);
			std::optional<float> bend_x;
			const unsigned deferred_slot = link.target == Pass::kDeferredLighting ? getDeferredInputSlot(link.source) : 0;
			if (deferred_slot != 0)
			{
				const float slot = static_cast<float>(deferred_slot) / (kDeferredLightingInputCount + 1);
				start.y = from.y + source_height * 0.65f;
				end.y = to.y + target_height * slot;
				bend_x = to.x - column_gap * slot;
			}
			else if (link.target == Pass::kReflectionComposite && (link.source == Pass::kSsr || link.source == Pass::kSoftwareSpecular))
			{
				end.y = to.y + target_height * (link.source == Pass::kSsr ? 0.35f : 0.65f);
			}
			else if (vertical && bypass_cards)
			{
				// Route around the cards for the stages bypassed by this connection.
				start = ImVec2(from.x + width, from.y + source_height * 0.5f);
				end = ImVec2(to.x + width, to.y + target_height * 0.5f);
				bend_x = start.x + kPassMapBypassMargin * scale;
			}
			const auto highlight = preview ? std::optional{ kElevatedMetricColor } : getPassMapLinkColor(link, focus.resource);
			PassMapArrow& arrow = arrows.emplace_back(PassMapArrow{ &link, start, end, vertical, highlight });
			if (!vertical && bypass_cards)
			{
				// Keep long links in a gap between rows and clear of the column headings.
				const float row_gap = (layout.row_stride - layout.height) * view.zoom;
				const float lane = 0.35f + 0.15f * (source->row % 3);
				const float lane_y = target->row == 0 ? to.y + node_height(*target) + row_gap * lane : to.y - row_gap * lane;
				const float exit_x = start.x + column_gap * lane;
				const float entry_x = bend_x.value_or(end.x - column_gap * 0.5f);
				arrow.path = { start, ImVec2(exit_x, start.y), ImVec2(exit_x, lane_y), ImVec2(entry_x, lane_y), ImVec2(entry_x, end.y), end };
				arrow.point_count = 6;
			}
			else if (bend_x)
			{
				arrow.path = { start, ImVec2(*bend_x, start.y), ImVec2(*bend_x, end.y), end };
				arrow.point_count = 4;
			}
			if (can_point_at_link)
			{
				const float distance_squared = getPassMapArrowDistanceSquared(arrow, mouse);
				if (distance_squared < hover_distance_squared)
				{
					hovered = &arrow;
					hover_distance_squared = distance_squared;
				}
			}
		}

		for (const PassMapArrow& arrow : arrows)
		{
			if (!arrow.highlight)
			{
				const ImU32 color = focus_active ? IM_COL32(64, 73, 78, 102) : IM_COL32(91, 150, 141, 220);
				drawPassMapLink(draw_list, arrow, color, scale);
			}
		}
		for (const PassMapArrow& arrow : arrows)
		{
			if (arrow.highlight)
			{
				drawPassMapLink(draw_list, arrow, ImGui::GetColorU32(*arrow.highlight), scale);
			}
		}
		if (hovered)
		{
			ImVec4 color = hovered->highlight.value_or(kNormalMetricColor);
			color.w *= !focus_active || hovered->highlight ? 1.0f : 0.48f;
			drawPassMapLink(draw_list, *hovered, ImGui::GetColorU32(color), scale);
		}

		for (const PassMapNode& node : nodes)
		{
			const PassControls* pass = findPassMapPass(node.pass);
			if (!pass || (visible_passes & passMask(node.pass)) == 0)
			{
				continue;
			}

			const ImVec2 minimum = position(node);
			const float height = node_height(node);
			const ImVec2 maximum(minimum.x + width, minimum.y + height);
			if (!ImGui::IsRectVisible(minimum, maximum))
			{
				continue;
			}
			if (node.linked_tab != EPassMapTab::kNone)
			{
				const auto color = getPassMapDependencyColor(passMask(pass->pass), dependencies);
				ImGui::SetCursorScreenPos(minimum);
				ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, scale);
				ImGui::PushStyleColor(ImGuiCol_Border, color.value_or(kNormalMetricColor));
				if (ImGui::Button(node.label, ImVec2(width, height)))
				{
					navigation.requested_tab = node.linked_tab;
				}
				ImGui::SetItemTooltip("Go to the %s tab.", kPassMapTabNames[static_cast<size_t>(node.linked_tab)].data());
				ImGui::PopStyleColor();
				ImGui::PopStyleVar();
				continue;
			}
			const bool gi_group = pass->pass == Pass::kGlobalIllumination;
			const bool ao_pass = pass->pass == Pass::kSsao;
			const bool gi_child = isGiPass(pass->pass);
			using State = render::ERenderPassStatus;
			const State state = statuses.get(pass->pass);
			const bool scheduled = wasPassScheduled(state);
			const bool enabled = pass->enabled ? pass->enabled(settings) && (!gi_child || settings.indirect_diffuse.enabled) : scheduled;
			const bool selected = focused_pass == pass;
			const PassMask mask = passMask(pass->pass) | (gi_group ? kGiPasses : 0);
			const bool writes = focused_resource && (focused_resource->writers & mask) != 0;
			const bool reads = focused_resource && (focused_resource->readers & mask) != 0;
			const auto dependency_color = getPassMapDependencyColor(passMask(pass->pass), dependencies);
			const bool on_resource_link = focused_resource && std::ranges::any_of(arrows, [&pass](const PassMapArrow& arrow)
			{
				return arrow.highlight && (arrow.link->source == pass->pass || arrow.link->target == pass->pass);
			});
			const bool dimmed = focus_active && !selected && !writes && !reads && !on_resource_link && !dependency_color;
			const PassMapGpuTiming& timing = gpu_timings[static_cast<size_t>(pass->pass)];
			const float milliseconds = getPassMapGpuMilliseconds(timing, show_average);
			const bool has_gpu_time = hasPassMapGpuTime(timing, milliseconds) && (show_average || scheduled);
			const auto gpu_color = max_gpu_time && has_gpu_time && scheduled
				? std::optional{ getPassMapGpuLoadColor(milliseconds, *max_gpu_time) } : std::nullopt;
			ImU32 background = dimmed ? IM_COL32(24, 29, 32, 255) :
				(enabled ? IM_COL32(25, 43, 46, 255) : IM_COL32(27, 31, 35, 255));
			if (gpu_color)
			{
				const float tint = dimmed ? 0.08f : 0.22f;
				background = ImGui::ColorConvertFloat4ToU32(ImLerp(ImGui::ColorConvertU32ToFloat4(background), *gpu_color, tint));
			}
			ImU32 border = dimmed ? IM_COL32(45, 53, 57, 255) :
				(enabled ? IM_COL32(77, 130, 120, 255) : IM_COL32(63, 71, 76, 255));
			if (selected || writes || reads)
			{
				const ImVec4 color = writes && reads ? kPassMapReadWriteColor : (reads ? kPassMapReaderColor : kNormalMetricColor);
				border = ImGui::GetColorU32(color);
			}
			else if (dependency_color)
			{
				border = ImGui::GetColorU32(*dependency_color);
			}
			draw_list.AddRectFilled(minimum, maximum, background, 5.0f * scale);
			const float border_width = selected || writes || reads ? 2.0f : (dependency_color ? 1.5f : 1.0f);
			draw_list.AddRect(minimum, maximum, border, 5.0f * scale, 0, border_width * scale);
			if (gpu_color)
			{
				const ImVec2 mark_min(minimum.x + 2.0f * scale, minimum.y + 6.0f * scale);
				const ImVec2 mark_max(minimum.x + 5.0f * scale, maximum.y - 6.0f * scale);
				ImVec4 marker_color = *gpu_color;
				marker_color.w *= dimmed ? 0.52f : 1.0f;
				draw_list.AddRectFilled(mark_min, mark_max, ImGui::GetColorU32(marker_color), 1.0f * scale);
			}

			ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (dimmed ? 0.52f : 1.0f));
			ImGui::PushID(pass->name);
			const float padding = 8.0f * scale;
			ImGui::SetCursorScreenPos(ImVec2(minimum.x + padding, minimum.y + 4.0f * scale));
			{
				const render::ImGuiFontScope title(1.0f, title_font);
				ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(enabled ? ImGuiCol_Text : ImGuiCol_TextDisabled));
				if (ImGui::Selectable(node.label ? node.label : pass->name, selected, 0, ImVec2(width - 2.0f * padding, ImGui::GetTextLineHeight())))
				{
					focus.setPass(pass->pass);
				}
				ImGui::PopStyleColor();
			}
			const char* access = writes && reads ? "\nReads and writes the focused resource." : (writes ? "\nWrites the focused resource." :
				(reads ? "\nReads the focused resource." : ""));
			ImGui::SetItemTooltip("%s\nLeft-click to focus. Right-click to clear focus.%s", pass->name, access);
			ImGui::SetCursorScreenPos(ImVec2(minimum.x + padding, minimum.y + ImGui::GetFrameHeight() + 3.0f * scale));
			if (pass->enabled && !gi_child)
			{
				changed |= drawPassEnabled("Enabled", *pass, settings);
				ImGui::SameLine();
			}
			if (ImGui::SmallButton(pass->enabled ? "Settings" : "Profile"))
			{
				selection = gi_child ? findPassMapPass(Pass::kGlobalIllumination) : pass;
			}
			ImGui::SetItemTooltip(pass->enabled ? "Open Settings / Profile for %s." : "Open Profile for %s.",
				gi_child ? "Indirect Diffuse" : pass->name);
			if (gi_group)
			{
				ImGui::SameLine();
				if (ImGui::SmallButton(navigation.gi_expanded ? "-##GiPasses" : "+##GiPasses"))
				{
					navigation.gi_expanded = !navigation.gi_expanded;
					if (!navigation.gi_expanded && isGiPass(focus.pass))
					{
						focus.setPass(Pass::kGlobalIllumination);
					}
					ImGui::MarkIniSettingsDirty();
				}
				ImGui::SetItemTooltip(navigation.gi_expanded ? "Collapse GI passes" : "Expand GI passes");
			}

			const char* timing_prefix = show_average ? "AVG" : "GPU";
			char timing_label[64];
			if (has_gpu_time)
			{
				std::snprintf(timing_label, sizeof(timing_label), "%s %.3f ms", timing_prefix, milliseconds);
				if (ImGui::CalcTextSize(timing_label).x > (width - 2.0f * padding) * 0.6f)
				{
					std::snprintf(timing_label, sizeof(timing_label), "%s %.3g ms", timing_prefix, milliseconds);
				}
			}
			else
			{
				std::snprintf(timing_label, sizeof(timing_label), "%s --", timing_prefix);
			}

			float metrics_y = minimum.y + 2.0f * ImGui::GetFrameHeight() + 3.0f * scale;
			const float left_x = minimum.x + padding;
			if (gi_group || ao_pass)
			{
				ImGui::SetCursorScreenPos(ImVec2(left_x, metrics_y));
				ImGui::SetNextItemWidth(width - 2.0f * padding);
				if (ao_pass)
				{
					drawAoMethodPicker("##AOMode", renderer);
				}
				else if (drawGiMethodPicker("##GIMode", renderer, settings, true))
				{
					changed = true;
					if (renderer.getPassResourcePreview() == Resource::kNone && renderer.getRenderSettings().debug_view == DebugView::kFinal)
					{
						navigation.preview_link = 0;
					}
				}
				metrics_y += layout.method_control_height * view.zoom;
			}
			const float timing_x = std::max(left_x, maximum.x - padding - ImGui::CalcTextSize(timing_label).x);
			const float status_right = std::max(left_x, timing_x - 8.0f * scale);
			const float text_height = ImGui::GetTextLineHeight();
			const ImVec2 status_start(left_x, metrics_y);
			const ImVec2 status_end(status_right, metrics_y + text_height);
			const bool has_skip_reason = !scheduled && state != State::kDisabled && state != State::kPending;
			const ImVec4 status_color = scheduled ? kNormalMetricColor :
				(has_skip_reason ? kElevatedMetricColor : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
			const char* status_label = getPassStatusLabel(state);
			const char* active_method = nullptr;
			if (gi_group && scheduled)
			{
				active_method = getGiMethodLabel(statuses.gi_method);
				status_label = statuses.gi_method == getConfiguredGiMethod(settings) ? "Running" : getGiMethodLabel(statuses.gi_method, true);
			}
			else if (ao_pass && scheduled)
			{
				active_method = getAoMethodLabel(statuses.ao_method);
				status_label = statuses.ao_method == renderer.getRenderSettings().ambient_occlusion ? "Running" : active_method;
			}
			ImGui::SetCursorScreenPos(status_start);
			ImGui::Dummy(ImVec2(status_right - left_x, text_height));
			ImGui::PushStyleColor(ImGuiCol_Text, status_color);
			ImGui::RenderTextEllipsis(&draw_list, status_start, status_end, status_right, status_right, status_label, nullptr, nullptr);
			ImGui::PopStyleColor();
			ImGui::SetItemTooltip(has_skip_reason ? "Skipped: %s" : "Frame status: %s", active_method ? active_method : status_label);

			ImGui::SetCursorScreenPos(ImVec2(timing_x, metrics_y));
			if (has_gpu_time)
			{
				ImGui::TextUnformatted(timing_label);
				const char* tooltip = show_average ? "Average GPU time across %u scope(s)." : "Latest GPU sample at freeze (%u scope(s)).";
				ImGui::SetItemTooltip(tooltip, timing.sample_count);
			}
			else
			{
				ImGui::TextDisabled("%s", timing_label);
				ImGui::SetItemTooltip("No GPU timing sample available.");
			}
			if (!view.dragging && ImGui::IsWindowHovered() && ImRect(minimum, maximum).Contains(mouse))
			{
				if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
				{
					focus = {};
				}
				else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive())
				{
					focus.setPass(pass->pass);
				}
			}
			ImGui::PopID();
			ImGui::PopStyleVar();
		}

		ImGui::PopStyleVar(3);
		canvas_font.reset();
		handlePassMapResourceLinks(arrows, hovered, resources, renderer, focus, navigation.preview_link);
		ImGui::SetCursorScreenPos(anchor);
		ImGui::Dummy(canvas_size);
	}
	ImGui::EndChild();
	return selection;
}


static void drawPassMapToolbar(PassMapNavigation& navigation, PassMapFocus& focus, PassMapFrameState& frame,
	const render::RenderPassFrameStatus& live_statuses, const render::PassMapResourceInfos& live_resources,
	const render::PassMapFrameGraph& live_graph)
{
	const float scale = ImGui::GetFontSize() / 13.0f;
	const float status_width = 106.0f * scale;
	const float focus_width = 168.0f * scale;
	const ImGuiStyle& style = ImGui::GetStyle();
	const float freeze_width = std::max(ImGui::CalcTextSize("Freeze Frame").x, ImGui::CalcTextSize("Resume Live").x);
	const bool canvas = navigation.active_tab != EPassMapTab::kRenderGraph;
	const float toolbar_width = !canvas ? freeze_width + 2.0f * style.FramePadding.x :
		ImGui::CalcTextSize("Fit to View").x + ImGui::CalcTextSize("250%").x + freeze_width +
		ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + ImGui::CalcTextSize("GPU load").x + status_width + focus_width +
		4.0f * style.FramePadding.x + 5.0f * style.ItemSpacing.x;
	const bool scroll_toolbar = ImGui::GetContentRegionAvail().x < toolbar_width;
	constexpr ImGuiWindowFlags kToolbarFlags = ImGuiWindowFlags_AlwaysHorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	const float toolbar_height = ImGui::GetFrameHeight() + style.ScrollbarSize;
	if (!scroll_toolbar || ImGui::BeginChild("Pass Map Toolbar", ImVec2(0.0f, toolbar_height), ImGuiChildFlags_None, kToolbarFlags))
	{
		if (canvas)
		{
			PassMapCanvasView& active_view = navigation.getView(navigation.active_tab);
			if (ImGui::Button("Fit to View"))
			{
				active_view.fit_pending = true;
			}
			ImGui::SetItemTooltip("Scroll to zoom. Drag with the middle mouse button to pan.");
			ImGui::SameLine();
			ImGui::TextDisabled("%.0f%%", active_view.zoom * 100.0f);

			ImGui::SameLine();
		}
		const ImVec4 freeze_color = frame.frozen ? kElevatedMetricColor : ImGui::GetStyleColorVec4(ImGuiCol_Text);
		ImGui::PushStyleColor(ImGuiCol_Text, freeze_color);
		if (ImGui::Button(frame.frozen ? "Resume Live###FreezeFrame" : "Freeze Frame###FreezeFrame"))
		{
			if (frame.frozen)
			{
				frame.frozen.reset();
			}
			else
			{
				frame.frozen = PassMapFrameSnapshot{ live_statuses, live_resources, live_graph, frame.gpu_timings };
			}
		}
		ImGui::PopStyleColor();
		ImGui::SetItemTooltip("Freeze pass statuses, connections, resource parameters, and GPU timings. Debug View shows live rendering.");

		if (canvas)
		{
			ImGui::SameLine();
			int selected = static_cast<int>(navigation.status_filter);
			ImGui::SetNextItemWidth(status_width);
			if (ImGui::Combo("##PassStatus", &selected, "All passes\0Executed\0Skipped\0"))
			{
				navigation.status_filter = static_cast<EPassMapStatusFilter>(selected);
				ImGui::MarkIniSettingsDirty();
			}
			ImGui::SetItemTooltip("Filter cards and links by the displayed frame status.");

			ImGui::SameLine();
			if (ImGui::Checkbox("GPU load", &navigation.color_gpu_load))
			{
				ImGui::MarkIniSettingsDirty();
			}
			ImGui::SetItemTooltip("Color passes by the displayed GPU time across both tabs. Blue is low, amber is medium, and red is high.");
			ImGui::SameLine();
			drawPassMapFocusControls(focus, navigation.dependency_mode, focus_width);
		}
	}
	if (scroll_toolbar)
	{
		ImGui::EndChild();
	}
}


static void drawRecordedGraph(const render::GraphRecording& frame, render::IRenderDevice& device)
{
	if (frame.nodes.empty())
	{
		ImGui::TextDisabled("Waiting for a recorded frame");
		return;
	}
	std::unordered_map<uint64_t, uint64_t> allocations;
	for (const auto& entry : device.getResourceManager().getGpuMemoryBreakdown())
	{
		allocations[entry.id] = entry.bytes;
	}
	const auto& stats = frame.stats;
	ImGui::TextDisabled("%zu nodes    %zu resources    %zu culled    %zu skipped by guard",
		frame.nodes.size(), frame.resources.size(), frame.culled, stats.guarded);
	ImGui::Text("CPU (ms)   Declare %.3f    Compile %.3f    Bind %.3f    Record %.3f",
		stats.declare_ms, stats.compile_ms, stats.bind_ms, stats.record_ms);
	ImGui::Text("Graph states   %zu requested    %zu reused    %zu UAV barriers",
		stats.state_requests, stats.reused_states, stats.uav_barriers);
	constexpr double mib = 1024.0 * 1024.0;
	ImGui::Text("Transient plan (DEFAULT)   %zu resources / %.2f MiB    %zu slots / %.2f MiB    Saved %.2f MiB",
		stats.logical_count, stats.logical_bytes / mib, stats.slot_count, stats.physical_bytes / mib,
		(stats.logical_bytes - stats.physical_bytes) / mib);
	if (!frame.issues.empty() && ImGui::TreeNode("Access issues", "Access issues (%zu)", frame.issues.size()))
	{
		for (const auto& issue : frame.issues)
			ImGui::TextColored(ImVec4(1.f, .55f, .3f, 1.f), "%s / %s - %s", frame.nodes[issue.node].name.c_str(),
				issue.resource.c_str(), issue.reason.c_str());
		ImGui::TreePop();
	}
	if (!ImGui::BeginTable("Recorded passes", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
		ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV))
	{
		return;
	}
	ImGui::TableSetupScrollFreeze(0, 1);
	ImGui::TableSetupColumn("Pass / resource", ImGuiTableColumnFlags_WidthStretch, 2.4f);
	ImGui::TableSetupColumn("Access");
	ImGui::TableSetupColumn("Producer");
	ImGui::TableSetupColumn("First - last");
	ImGui::TableSetupColumn("Physical ID");
	ImGui::TableSetupColumn("Memory");
	ImGui::TableHeadersRow();
	std::vector<size_t> producer(frame.resources.size());
	for (size_t i = 0; i < frame.nodes.size(); ++i)
	{
		const auto& node = frame.nodes[i];
		ImGui::PushID(static_cast<int>(i));
		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(0);
		const bool open = ImGui::TreeNodeEx("Pass", ImGuiTreeNodeFlags_SpanFullWidth, "%03zu   %s", i + 1, node.name.c_str());
		ImGui::TableSetColumnIndex(1);
		ImGui::TextDisabled("%s", node.group ? "Group" : "GPU");
		for (const auto& access : node.accesses)
		{
			const auto& resource = frame.resources[access.resource];
			auto& writer = producer[access.resource];
			if (open)
			{
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(resource.name.c_str());
				if (ImGui::IsItemHovered())
				{
					if (resource.width) ImGui::SetTooltip("%u x %u", resource.width, resource.height);
					else if (resource.bytes) ImGui::SetTooltip("%zu bytes", resource.bytes);
				}
				ImGui::TableSetColumnIndex(1);
				ImGui::TextUnformatted(access.write ? (access.read ? "Read + write" : "Write") : "Read");
				ImGui::TableSetColumnIndex(2);
				if (access.read && writer)
				{
					ImGui::Text("%03zu", writer);
					if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", frame.nodes[writer - 1].name.c_str());
				}
				else if (access.read) ImGui::TextDisabled("External");
				ImGui::TableSetColumnIndex(3);
				ImGui::Text("%zu - %zu", resource.first + 1, resource.last + 1);
				if (resource.id != render::internal::kInvalidResourceID)
				{
					ImGui::TableSetColumnIndex(4);
					ImGui::Text("%llu%s", static_cast<unsigned long long>(resource.id), resource.transient ? " (pool)" : "");
					ImGui::TableSetColumnIndex(5);
					if (const auto it = allocations.find(resource.id); it != allocations.end())
						ImGui::Text("%.2f MiB", double(it->second) / 1048576.0);
					else ImGui::TextDisabled("--");
				}
			}
			if (access.write) writer = i + 1;
		}
		if (open) ImGui::TreePop();
		ImGui::PopID();
	}
	ImGui::EndTable();
}


const PassControls* drawPassMap(render::IRenderer& renderer, render::IRenderDevice& device, bool& open, bool& pinned, PassMapFrameState& frame,
	PassMapFocus& focus, PassMapNavigation& navigation, ImFont* title_font)
{
	const PassControls* selection = nullptr;
	const ImVec2 viewport_size = ImGui::GetMainViewport()->WorkSize;
	ImGui::SetNextWindowSize(ImVec2(std::min(1120.0f, viewport_size.x * 0.94f), std::min(740.0f, viewport_size.y * 0.92f)), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowBgAlpha(0.98f);
	if (beginPinnableWindow("Pass Map", open, pinned))
	{
		RenderPassSettings settings = renderer.getRenderSettings().passes;
		const render::RenderPassFrameStatus& live_statuses = renderer.getPassFrameStatus();
		const render::PassMapResourceInfos& live_resources = renderer.getPassMapResourceInfos();
		bool changed = false;
		const render::PassMapFrameGraph& live_graph = renderer.getPassMapFrameGraph();
		if (renderer.getPassResourcePreview() == Resource::kNone && renderer.getRenderSettings().debug_view == DebugView::kFinal)
		{
			navigation.preview_link = 0;
		}
		drawPassMapToolbar(navigation, focus, frame, live_statuses, live_resources, live_graph);
		const render::RenderPassFrameStatus& statuses = frame.frozen ? frame.frozen->statuses : live_statuses;
		const render::PassMapResourceInfos& resources = frame.frozen ? frame.frozen->resources : live_resources;
		PassMapGpuTimings gpu_timings = frame.frozen ? frame.frozen->gpu_timings : frame.gpu_timings;
		gpu_timings[static_cast<size_t>(Pass::kGlobalIllumination)] = getGiGpuTiming(statuses, gpu_timings);
		const bool show_average = !frame.frozen;
		const auto max_gpu_time = navigation.color_gpu_load && navigation.status_filter != EPassMapStatusFilter::kSkipped
			? getPassMapMaxGpuTime(statuses, gpu_timings, show_average) : std::nullopt;
		const render::PassMapFrameGraph& graph = frame.frozen ? frame.frozen->graph : live_graph;
		if (drawPassMapResourceDetails(resources, graph, focus.resource, navigation.preview_link != 0))
		{
			renderer.setDebugView(DebugView::kFinal);
			navigation.preview_link = 0;
		}

		const auto connections = graph.getConnections();
		const PassMapDependencies dependencies = getPassMapDependencies(connections, focus.pass, navigation.dependency_mode);
		const PassMask visible_passes = getPassMapVisiblePasses(statuses, navigation.status_filter) &
			(navigation.gi_expanded ? ~PassMask{ 0 } : ~kGiPasses);
		if (ImGui::BeginTabBar("Pass Map Views"))
		{
			const auto select_tab = [&](EPassMapTab tab)
			{
				if (navigation.requested_tab == tab)
				{
					navigation.requested_tab = EPassMapTab::kNone;
				}
				if (navigation.requested_tab == EPassMapTab::kNone && navigation.active_tab != tab)
				{
					navigation.active_tab = tab;
					ImGui::MarkIniSettingsDirty();
				}
			};
			const auto draw_tab = [&](EPassMapTab tab, const char* label, const char* canvas, std::span<const char* const> columns,
				std::span<const PassMapNode> nodes)
			{
				const ImGuiTabItemFlags flags = navigation.requested_tab == tab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
				const PassMask related_passes = focus.pass == Pass::kCount ? 0 :
					(dependencies.upstream | dependencies.downstream) & ~passMask(focus.pass) & visible_passes;
				const auto count = std::ranges::count_if(nodes, [related_passes](const PassMapNode& node)
				{
					return (related_passes & passMask(node.pass)) != 0;
				});
				const std::string tab_label = count != 0 ? std::format("{} ({})###{}", label, count, label) : std::format("{}###{}", label, label);
				if (ImGui::BeginTabItem(tab_label.c_str(), nullptr, flags))
				{
					select_tab(tab);
					const bool has_visible_passes = std::ranges::any_of(nodes, [visible_passes](const PassMapNode& node)
					{
						return (visible_passes & passMask(node.pass)) != 0;
					});
					if (has_visible_passes)
					{
						const PassMask canvas_passes = visible_passes | passMask(Pass::kPostprocess);
						const auto links = getPassMapLinks(connections, tab, dependencies, focus.pass, canvas_passes, navigation.gi_expanded);
						selection = drawPassMapCanvas(canvas, columns, nodes, links, settings, statuses, resources, gpu_timings, renderer,
							focus, graph, dependencies, canvas_passes, max_gpu_time, show_average, navigation, tab, title_font, changed);
					}
					else
					{
						ImGui::TextDisabled("No passes match this filter.");
					}
					ImGui::EndTabItem();
				}
			};
			draw_tab(EPassMapTab::kFrame, "Frame", "Frame Passes", kFrameMapColumns, kFrameMapNodes);
			draw_tab(EPassMapTab::kPostprocess, "Postprocess", "Postprocess Passes", kPostprocessMapColumns, kPostprocessMapNodes);
			const auto flags = navigation.requested_tab == EPassMapTab::kRenderGraph ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
			if (ImGui::BeginTabItem("Render Graph", nullptr, flags))
			{
				select_tab(EPassMapTab::kRenderGraph);
				drawRecordedGraph(graph.recording, device);
				ImGui::EndTabItem();
			}
			ImGui::EndTabBar();
		}
		if (changed)
		{
			renderer.setPassSettings(settings);
		}
	}
	ImGui::End();
	return selection;
}

}  // namespace engine
