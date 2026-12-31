#include "passprofile.hpp"
#include "passcontrols.hpp"
#include "widgets.hpp"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <vector>


namespace engine {

#ifdef BOREAL_PROFILING

struct TimingNode
{
	std::string name;
	std::vector<TimingNode> children;
	const core::TimingStatistics* history = nullptr;
};


static void addTimingNode(TimingNode& root, std::string_view path, const core::TimingStatistics& history)
{
	TimingNode* node = &root;
	for (;;)
	{
		const size_t separator = path.find('/');
		const std::string_view name = path.substr(0, separator);
		const auto child = std::ranges::find(node->children, name, &TimingNode::name);
		if (child == node->children.end())
		{
			node->children.push_back({ std::string(name), {}, nullptr });
			node = &node->children.back();
		}
		else
		{
			node = &*child;
		}
		if (separator == std::string_view::npos)
		{
			node->history = &history;
			return;
		}
		path.remove_prefix(separator + 1);
	}
}


static void drawTimingValue(float milliseconds, bool measured, bool highlight)
{
	char label[32] = "--";
	if (measured)
	{
		std::snprintf(label, sizeof(label), "%.3f", milliseconds);
	}
	const float space = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(label).x;
	if (space > 0.0f)
	{
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + space);
	}
	if (!measured)
	{
		ImGui::TextDisabled("%s", label);
	}
	else if (highlight)
	{
		ImGui::TextColored(kElevatedMetricColor, "%s", label);
		ImGui::SetItemTooltip("Highest average among active sibling zones.");
	}
	else
	{
		ImGui::TextUnformatted(label);
	}
}


static void drawTimingRows(const std::vector<TimingNode>& nodes, core::TimingStatistics::Clock::time_point now, bool expand_roots = false)
{
	constexpr ImVec4 kHighlightColor(kElevatedMetricColor.x, kElevatedMetricColor.y, kElevatedMetricColor.z, 0.14f);
	float max_sibling_average = 0.0f;
	size_t active_siblings = 0;
	for (const TimingNode& node : nodes)
	{
		if (node.history && node.history->isActive(now))
		{
			max_sibling_average = (std::max)(max_sibling_average, node.history->getAverage());
			++active_siblings;
		}
	}

	for (const TimingNode& node : nodes)
	{
		const core::TimingStatistics* history = node.history;
		const bool active = history && history->isActive(now);
		const bool stale = history && !active;
		const bool highlight = active && active_siblings > 1 && max_sibling_average > 0.0f && history->getAverage() == max_sibling_average;
		const bool is_leaf = node.children.empty();
		const ImGuiTreeNodeFlags node_flags = is_leaf ? ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen :
			(expand_roots ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);

		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(0);
		if (highlight)
		{
			ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, ImGui::GetColorU32(kHighlightColor));
		}
		if (stale)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		}
		const bool expanded = ImGui::TreeNodeEx(node.name.c_str(), node_flags | ImGuiTreeNodeFlags_SpanAvailWidth);
		const std::array<float, 3> values = history
			? std::array{ history->getLatest(), history->getAverage(), history->getMaximum() } : std::array<float, 3>{};
		for (int index = 0; index < static_cast<int>(values.size()); ++index)
		{
			ImGui::TableSetColumnIndex(index + 1);
			drawTimingValue(values[index], history != nullptr, highlight && index == 1);
		}
		if (stale)
		{
			ImGui::PopStyleColor();
		}
		if (expanded && !is_leaf)
		{
			drawTimingRows(node.children, now);
			ImGui::TreePop();
		}
	}
}


static void drawTimingTable(const TimingNode& root, const char* zone_column, bool expand_roots)
{
	constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV;
	if (ImGui::BeginTable("Timing zones", 4, kFlags))
	{
		const float time_column_width = ImGui::CalcTextSize("00000.000").x;
		ImGui::TableSetupColumn(zone_column, ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_IndentEnable);
		ImGui::TableSetupColumn("Last (ms)", ImGuiTableColumnFlags_WidthFixed, time_column_width);
		ImGui::TableSetupColumn("Avg (ms)", ImGuiTableColumnFlags_WidthFixed, time_column_width);
		ImGui::TableSetupColumn("Peak (ms)", ImGuiTableColumnFlags_WidthFixed, time_column_width);
		ImGui::TableHeadersRow();
		drawTimingRows(root.children, core::TimingStatistics::Clock::now(), expand_roots);
		ImGui::EndTable();
	}
}


static std::span<const char* const> getPassProfilePaths(const PassControls& pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& frame)
{
	static constexpr const char* kTranslucency[] = { "/Deferred renderer/Forward translucency" };
	switch (pass.pass)
	{
	case Pass::kForwardTranslucency: return kTranslucency;
	default: break;
	}
	return getPassTimingPaths(pass, settings, frame);
}


static std::string_view getPassProfileStagePath(std::string_view recorded_path, std::span<const char* const> paths)
{
	const size_t renderer_start = recorded_path.find("Deferred renderer/");
	if (renderer_start == std::string_view::npos || (renderer_start != 0 && recorded_path[renderer_start - 1] != '/'))
	{
		return {};
	}
	recorded_path.remove_prefix(renderer_start);
	for (std::string_view path : paths)
	{
		const size_t name_offset = path.find_last_of('/');
		path.remove_prefix(1);
		if (recorded_path == path || (recorded_path.starts_with(path) && recorded_path[path.size()] == '/'))
		{
			return recorded_path.substr(name_offset);
		}
	}
	return {};
}


static void drawPassProfileTimings(std::span<const char* const> paths, const core::Profiler::Timings& gpu_timings)
{
	struct Stage
	{
		std::string_view path;
		const core::Profiler::Timing* timing;
	};
	std::vector<Stage> stages;
	uint64_t frame = 0;
	for (const auto& [recorded_path, timing] : gpu_timings)
	{
		if (timing.gpu_frame == 0 || timing.gpu_frame < frame)
		{
			continue;
		}
		const std::string_view stage_path = getPassProfileStagePath(recorded_path, paths);
		if (stage_path.empty())
		{
			continue;
		}
		if (timing.gpu_frame > frame)
		{
			frame = timing.gpu_frame;
			stages.clear();
		}
		stages.push_back({ stage_path, &timing });
	}
	if (stages.empty())
	{
		ImGui::TextDisabled("Waiting for a completed GPU sample.");
		return;
	}

	std::ranges::stable_sort(stages, {}, [](const Stage& stage) { return stage.timing->order; });
	const auto now = core::TimingStatistics::Clock::now();
	bool has_recent_samples = false;
	TimingNode root;
	for (const Stage& stage : stages)
	{
		addTimingNode(root, stage.path, stage.timing->statistics);
		has_recent_samples |= stage.timing->statistics.isActive(now);
	}
	ImGui::TextDisabled("GPU frame %llu%s", static_cast<unsigned long long>(frame), has_recent_samples ? "" : "  |  Waiting for a new sample");
	ImGui::SetItemTooltip("Last is the latest invocation in this GPU frame.\n"
		"Avg is smoothed across samples. Peak is the highest sample in the current history.");
	drawTimingTable(root, "GPU stage", true);
}


void drawPassProfile(const PassControls& pass, const render::IRenderer& renderer, const core::Profiler::Snapshot& timings,
	bool detailed_timings_enabled, const PassMapFrameSnapshot* frozen)
{
	if (!detailed_timings_enabled)
	{
		ImGui::TextDisabled("Detailed timing collection is off.");
		return;
	}

	const auto& frame = frozen ? frozen->statuses : renderer.getPassFrameStatus();
	const auto& settings = frozen ? frozen->graph.settings : renderer.getPassMapFrameGraph().settings;
	const auto* sample = frozen ? (frozen->graph.gpu ? frozen->graph.gpu->tryRead() : nullptr) : &timings;
	if (!sample)
	{
		ImGui::TextDisabled("No completed GPU timings for the selected frame.");
		return;
	}
	if (frozen) ImGui::TextDisabled("Frozen frame #%llu", static_cast<unsigned long long>(frozen->graph.frame_id));
	const auto status = frame.get(pass.pass);
	if (!wasPassScheduled(status))
	{
		ImGui::TextDisabled("%s", getPassStatusLabel(status));
		return;
	}
	if (pass.pass == Pass::kSsao && frame.ao_method != settings.ambient_occlusion)
	{
		ImGui::TextDisabled("Waiting for the selected Ambient Occlusion method.");
		return;
	}
	if (pass.pass == Pass::kGlobalIllumination)
	{
		const PassMask executed = getGiMethodPasses(frame.gi_method);
		std::vector<const char*> paths;
		for (Pass method : { Pass::kSsgi, Pass::kSoftwareGi })
		{
			if ((executed & passMask(method)) != 0)
			{
				const auto method_paths = getPassProfilePaths(*findPassMapPass(method), settings, frame);
				paths.insert(paths.end(), method_paths.begin(), method_paths.end());
			}
		}
		drawPassProfileTimings(paths, sample->gpu);
		return;
	}
	const auto paths = getPassProfilePaths(pass, settings, frame);
	if (paths.empty())
	{
		ImGui::TextDisabled("No separate GPU timing.");
		return;
	}
	drawPassProfileTimings(paths, sample->gpu);
}

#endif


void drawBvhStats(render::IRenderer& renderer, bool& sample_traversal)
{
	const auto stats = renderer.getBvhStats();
	if (!stats)
	{
		if (renderer.getRayTracingSelection().active == render::ERayTracingBackend::kUnavailable)
			ImGui::TextDisabled("Ray tracing unavailable. See the startup log.");
		else ImGui::TextDisabled("Waiting for the shared tracing scene.");
		return;
	}
	const bool dxr = renderer.getRayTracingSelection().active == render::ERayTracingBackend::kDxr;
	constexpr std::array names = { "Flat BVH", "Compressed BVH4", "Compressed Wide BLAS/TLAS" };
	const auto mode = static_cast<size_t>(stats->mode);
	ImGui::Text("%s | LOD%u", dxr ? "DXR BLAS/TLAS" : names[mode], stats->geometry_lod);
	ImGui::TextDisabled("Revision %llu", static_cast<unsigned long long>(stats->revision));
	ImGui::SeparatorText("Geometry");
	ImGui::Text("Triangles  %u", stats->triangles);
	if (stats->instance_count != 0)
	{
		ImGui::Text("BLAS  %u   Instances  %u", stats->blas_count, stats->instance_count);
		if (!dxr) ImGui::Text("TLAS nodes  %llu", static_cast<unsigned long long>(stats->tlas_nodes));
	}
	if (!dxr)
	{
		ImGui::Text("Binary nodes  %llu", static_cast<unsigned long long>(stats->binary_nodes));
		ImGui::Text("Internal  %llu   Leaves  %llu", static_cast<unsigned long long>(stats->binary_nodes - stats->binary_leaves),
			static_cast<unsigned long long>(stats->binary_leaves));
	}
	if (!dxr && stats->wide_memory.buffer_bytes != 0)
	{
		if (stats->wide_nodes && stats->wide_leaves && stats->wide_records)
		{
			ImGui::Text("Wide nodes  %u", *stats->wide_nodes + *stats->wide_leaves);
			ImGui::Text("Internal  %u   Leaves  %u", *stats->wide_nodes, *stats->wide_leaves);
			if (stats->wide_record_capacity != 0)
			{
				ImGui::Text("Wide records  %u / %llu (%.1f%%)", *stats->wide_records,
					static_cast<unsigned long long>(stats->wide_record_capacity),
					100.0 * *stats->wide_records / stats->wide_record_capacity);
			}
			else
			{
				ImGui::Text("Wide records  %u / 0", *stats->wide_records);
			}
			ImGui::SetItemTooltip("Used GPU records versus reserved capacity. Uncompressed nodes store one record per child.");
		}
		else
		{
			ImGui::TextDisabled("Wide node count awaiting GPU readback.");
		}
	}
	if (!dxr && stats->alternate_roots != 0)
	{
		ImGui::Text("Alternate entry roots  %u", stats->alternate_roots);
		ImGui::Text("Alternate TLAS internal nodes  %u", stats->alternate_tlas_nodes);
	}
	ImGui::SeparatorText("GPU memory");
	const auto total = stats->getTotalMemory();
	ImGui::Text("Total allocated  %.2f MiB", total.allocated_bytes / kBytesPerMiB);
	ImGui::TextDisabled("%.2f MiB buffer capacity | %.1f B per scene triangle",
		total.buffer_bytes / kBytesPerMiB, static_cast<double>(total.allocated_bytes) / stats->triangles);
	if (ImGui::BeginTable("BVH memory", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
	{
		ImGui::TableSetupColumn("Buffer");
		ImGui::TableSetupColumn("Capacity (MiB)");
		ImGui::TableSetupColumn("Allocated (MiB)");
		ImGui::TableHeadersRow();
		const auto row = [](const char* label, const render::BvhMemoryStats& memory)
		{
			if (memory.buffer_bytes == 0)
			{
				return;
			}
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(label);
			ImGui::TableNextColumn();
			ImGui::Text("%.2f", memory.buffer_bytes / kBytesPerMiB);
			ImGui::TableNextColumn();
			ImGui::Text("%.2f", memory.allocated_bytes / kBytesPerMiB);
		};
		row("DXR BLAS", stats->native_blas_memory);
		row("DXR TLAS", stats->native_tlas_memory);
		row("TLAS update scratch", stats->update_scratch);
		row("Binary BVH", stats->binary_memory);
		row("Wide BVH", stats->wide_memory);
		row("Alternate TLAS", stats->alternate_tlas_memory);
		row("Instance / primitive remap", stats->remap_memory);
		ImGui::EndTable();
	}
	ImGui::Text("Build scratch (temporary)  %.2f MiB", stats->build_scratch.allocated_bytes / kBytesPerMiB);
	ImGui::TextWrapped("The total includes the active hierarchy and any retained update scratch. "
		"Temporary build scratch, retired hierarchies, ray buffers and surface shading data are excluded.");
	if (dxr) return;
	ImGui::SeparatorText("Traversal");
	ImGui::Checkbox("Sample traversal", &sample_traversal);
	ImGui::SetItemTooltip("Sample one in 64 ray slots in engine-owned scene traversal. Disable when measuring GPU time.");
	if (sample_traversal)
	{
		renderer.setRayTraceStatsEnabled(true, true);
		if (const auto rays = renderer.getRayTraceStats())
		{
			const auto row = [](const char* label, const render::BvhTraversalCounts& counts)
			{
				if (counts.sampled_rays != 0)
				{
					ImGui::Text("%s  %.2f nodes/ray  %.2f triangles/ray", label,
						static_cast<double>(counts.node_visits) / counts.sampled_rays,
						static_cast<double>(counts.triangle_tests) / counts.sampled_rays);
					ImGui::TextDisabled("%u sampled rays, %u node visits (~%.2f M/frame)", counts.sampled_rays,
						counts.node_visits, 64.0 * counts.node_visits / 1000000.0);
				}
			};
			row("Closest", rays->closest);
			row("Any", rays->any);
			if (rays->closest.sampled_rays == 0 && rays->any.sampled_rays == 0)
			{
				ImGui::TextDisabled("No engine-owned scene traversal samples.");
			}
		}
	}
}


void drawGiRayStats(render::IRenderer& renderer)
{
	renderer.setRayTraceStatsEnabled(true);
	const auto stats = renderer.getRayTraceStats();
	if (!stats)
	{
		if (renderer.getRayTracingSelection().active == render::ERayTracingBackend::kUnavailable)
			ImGui::TextDisabled("Ray tracing unavailable. See the startup log.");
		else ImGui::TextDisabled("Waiting for ray tracing counters.");
		return;
	}

	static constexpr std::array labels{
		"Diffuse / Primary (shared)", "Diffuse / Primary (GI)", "Diffuse / Bounce", "Diffuse / Sky bounce",
		"Diffuse / Sun shadow", "Diffuse / Point shadow", "Specular / Primary", "Specular / Bounce", "Specular / Sun shadow",
		"Specular / Point shadow"
	};
	static_assert(labels.size() == static_cast<size_t>(render::ERayTraceStage::kCount));

	const auto* backend = render::translateRayTracingBackendToString(renderer.getRayTracingSelection().active);
	ImGui::TextDisabled("%s | Frame %llu", backend, static_cast<unsigned long long>(stats->frame));
	if (!ImGui::BeginTable("Ray tracing counters", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
	{
		return;
	}
	ImGui::TableSetupColumn("Stage", ImGuiTableColumnFlags_WidthStretch);
	ImGui::TableSetupColumn("Sent", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("000000000").x);
	ImGui::TableSetupColumn("Valid", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("000000000").x);
	ImGui::TableSetupColumn("Clear", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("000000000").x);
	ImGui::TableSetupColumn("Valid %", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("100.0%").x);
	ImGui::TableHeadersRow();
	for (size_t index = 0; index < labels.size(); ++index)
	{
		const auto& stage = stats->stages[index];
		if (stage.submitted == 0)
		{
			continue;
		}
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(labels[index]);
		ImGui::TableNextColumn();
		ImGui::Text("%u", stage.submitted);
		ImGui::TableNextColumn();
		ImGui::Text("%u", stage.valid);
		ImGui::TableNextColumn();
		ImGui::Text("%u", stage.valid - stage.hits);
		ImGui::TableNextColumn();
		ImGui::Text("%.1f%%", 100.0f * stage.valid / stage.submitted);
	}
	ImGui::EndTable();
	for (const auto sun : { render::ERayTraceStage::kGiSun, render::ERayTraceStage::kSpecularSun })
	{
		const auto index = static_cast<size_t>(sun);
		const auto& stage = stats->stages[index];
		const uint32_t total = stage.valid + stage.csm_resolved;
		if (stage.submitted != 0 && renderer.getRenderSettings().passes.ray_tracing.sun_csm && total != 0)
		{
			ImGui::Text("%s: CSM %u / %u (%.1f%%), fallback %u (%.1f%%)", labels[index], stage.csm_resolved, total,
				100.0f * stage.csm_resolved / total, stage.valid, 100.0f * stage.valid / total);
		}
	}
	ImGui::TextDisabled("Traced counts active rays after visibility reuse.");
	ImGui::TextWrapped("Clear counts valid rays that found no geometry within their trace distance.");
	ImGui::TextWrapped("Diffuse closest hits supply both the sky and geometry GI signals.");
}

}  // namespace engine
