#include "passprofile.hpp"
#include "graphinspection.hpp"
#include "passcontrols.hpp"
#include "widgets.hpp"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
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


void drawTimingTree(const core::Profiler::Timings& timings)
{
	if (timings.empty())
	{
		ImGui::TextDisabled("No timing samples.");
		return;
	}

	using TimingEntry = core::Profiler::Timings::value_type;
	std::vector<const TimingEntry*> entries;
	entries.reserve(timings.size());
	for (const TimingEntry& timing : timings)
	{
		entries.push_back(&timing);
	}
	std::sort(entries.begin(), entries.end(), [](const TimingEntry* left, const TimingEntry* right)
	{
		return left->second.order < right->second.order;
	});

	TimingNode root;
	for (const TimingEntry* timing : entries)
	{
		addTimingNode(root, timing->first, timing->second.statistics);
	}
	drawTimingTable(root, "Zone", false);
}

#endif


float getPassMapGpuMilliseconds(const PassMapGpuTiming& timing, bool show_average)
{
	return show_average ? timing.average_milliseconds : timing.milliseconds;
}


bool hasPassMapGpuTime(const PassMapGpuTiming& timing, float milliseconds)
{
	return timing.frame != 0 && std::isfinite(milliseconds) && milliseconds >= 0.0f;
}

PassMapGpuTiming getGiGpuTiming(const render::RenderPassFrameStatus& statuses, const PassMapGpuTimings& timings)
{
	PassMapGpuTiming total;
	for (Pass pass : { Pass::kSsgi, Pass::kSoftwareGi })
	{
		const PassMapGpuTiming& timing = timings[static_cast<size_t>(pass)];
		if (!wasPassScheduled(statuses.get(pass)) || timing.frame < total.frame)
		{
			continue;
		}
		if (timing.frame > total.frame)
		{
			total = {};
			total.frame = timing.frame;
		}
		total.milliseconds += timing.milliseconds;
		total.average_milliseconds += timing.average_milliseconds;
		total.sample_count += timing.sample_count;
	}
	return total;
}


#ifdef BOREAL_PROFILING

static std::span<const char* const> getPassTimingPaths(const PassControls& pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& frame)
{
	static constexpr const char* kComputeSsao[] = { "/Deferred renderer/Compute SSAO", "/Deferred renderer/Compute SSAO blur" };
	static constexpr const char* kRasterSsao[] = { "/Deferred renderer/Raster SSAO", "/Deferred renderer/Raster SSAO blur" };
	static constexpr const char* kXeGtao[] = { "/Deferred renderer/XeGTAO", "/Deferred renderer/XeGTAO horizons",
		"/Deferred renderer/XeGTAO NRD", "/Deferred renderer/XeGTAO spatial", "/Deferred renderer/XeGTAO resolve" };
	static constexpr const char* kExposure[] = { "/Deferred renderer/Exposure histogram", "/Deferred renderer/Exposure" };
	static constexpr const char* kComputeTaa[] = { "/Deferred renderer/Compute TAA" };
	static constexpr const char* kSorting[] = {
		"/Deferred renderer/Sort opaque instances",
		"/Deferred renderer/Forward translucency/Sort visible translucent draws",
		"/Deferred renderer/Point light sort/Sort point lights by distance",
	};
	static constexpr const char* kMeshCulling[] = {
		"/Deferred renderer/Scatter mesh transforms", "/Deferred renderer/Upload mesh instances",
		"/Deferred renderer/Build opaque draw commands", "/Deferred renderer/Finalize indirect arguments",
		"/Deferred renderer/GPU mesh culling", "/Deferred renderer/GPU occlusion depth hierarchy",
		"/Deferred renderer/GPU occlusion culling",
	};
	static constexpr const char* kSsr[] = {
		"/Deferred renderer/Screen-space reflections", "/Deferred renderer/SSR depth hierarchy",
	};
	static constexpr const char* kSsgi[] = {
		"/Deferred renderer/SSGI depth hierarchy",
		"/Deferred renderer/Screen-space global illumination", "/Deferred renderer/SSGI filter",
		"/Deferred renderer/SSGI composite",
	};
	static constexpr const char* kIndirectDiffusePixels[] = {
		"/Deferred renderer/Indirect Diffuse/Depth hierarchy", "/Deferred renderer/Indirect Diffuse/Primary Rays",
		"/Deferred renderer/Diffuse closest hits", "/Deferred renderer/Sky misses", "/Deferred renderer/Sky denoise and resample",
		"/Deferred renderer/Indirect Diffuse/Surface Lighting", "/Deferred renderer/Diffuse bounce",
		"/Deferred renderer/Diffuse visibility", "/Deferred renderer/Diffuse shading", "/Deferred renderer/Diffuse filter",
		"/Deferred renderer/Diffuse resolve", "/Deferred renderer/Diffuse composite",
		"/Deferred renderer/Indirect Diffuse + Specular/Paired Primary",
		"/Deferred renderer/Trace paired sun shadows", "/Deferred renderer/Trace paired point shadows",
	};
	static constexpr const char* kIndirectSpecular[] = {
		"/Deferred renderer/Indirect Specular", "/Deferred renderer/Specular bounce", "/Deferred renderer/Specular visibility",
		"/Deferred renderer/Specular shading", "/Deferred renderer/Specular filter", "/Deferred renderer/Specular resolve",
	};
	static constexpr const char* kDirectional[] = {
		"/Deferred renderer/CSM receivers", "/Deferred renderer/CSM casters", "/Deferred renderer/DirectionalShadow",
		"/Deferred renderer/Shadow resolve",
	};
	static constexpr const char* kDeferredLighting[] = {
		"/Deferred renderer/DeferredLighting", "/Deferred renderer/Indirect Diffuse/Primary Rays",
		"/Deferred renderer/Diffuse closest hits", "/Deferred renderer/Sky misses", "/Deferred renderer/Sky denoise and resample",
	};
	static constexpr const char* kPostprocess[] = {
		"/Deferred renderer/Postprocess", "/Deferred renderer/Raster TAA", "/Deferred renderer/Compute TAA",
		"/Deferred renderer/Exposure", "/Deferred renderer/Exposure histogram", "/Deferred renderer/FXAA",
	};

	switch (pass.pass)
	{
	case Pass::kGpuMeshCulling: return kMeshCulling;
	case Pass::kSsr: return kSsr;
	case Pass::kGpuSorting: return kSorting;
	case Pass::kSsgi: return kSsgi;
	case Pass::kDirectionalShadows: return kDirectional;
	case Pass::kSoftwareSpecular: return kIndirectSpecular;
	case Pass::kSoftwareGi:
		return kIndirectDiffusePixels;
	case Pass::kDeferredLighting:
		// The shared primary traversal belongs to pixel GI when it consumes the hits, and to sky lighting otherwise.
		return isSoftwarePixelGi(frame.gi_method)
			? std::span<const char* const>(kDeferredLighting).first(1) : std::span<const char* const>(kDeferredLighting);
	case Pass::kPostprocess: return kPostprocess;
	case Pass::kExposure: return kExposure;
	case Pass::kSsao:
		if (settings.ambient_occlusion == render::EAmbientOcclusion::kXeGtao)
		{
			return kXeGtao;
		}
		if (settings.ambient_occlusion == render::EAmbientOcclusion::kCompute)
		{
			return kComputeSsao;
		}
		return kRasterSsao;
	case Pass::kTaa:
		if (settings.taa_implementation == render::ETaaImplementation::kCompute)
		{
			return kComputeTaa;
		}
		break;
	default: break;
	}
	return pass.gpu_path ? std::span<const char* const>(&pass.gpu_path, 1) : std::span<const char* const>{};
}


bool matchesGraphPass(const PassControls& pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& status, std::string_view node)
{
	if (pass.pass == Pass::kGlobalIllumination)
	{
		for (Pass method : { Pass::kSsgi, Pass::kSoftwareGi })
		{
			const auto* child = findPassMapPass(method);
			if (child && (getGiMethodPasses(status.gi_method) & passMask(method)) && matchesGraphPass(*child, settings, status, node))
				return true;
		}
		return false;
	}
	for (std::string_view path : getPassTimingPaths(pass, settings, status))
	{
		constexpr std::string_view root = "/Deferred renderer/";
		if (!path.starts_with(root)) continue;
		path.remove_prefix(root.size());
		if (path == node || (path.starts_with(node) && path[node.size()] == '/')) return true;
	}
	return false;
}


static const core::Profiler::Timing* findGpuTiming(const core::Profiler::Snapshot& timings, std::string_view path)
{
	const auto timing = std::find_if(timings.gpu.begin(), timings.gpu.end(), [path](const core::Profiler::Timings::value_type& entry)
	{
		const std::string_view recorded_path = entry.first;
		return recorded_path == path.substr(1) || recorded_path.ends_with(path);
	});
	return timing == timings.gpu.end() ? nullptr : &timing->second;
}


void updatePassMapGpuTimings(std::span<PassMapGpuTiming> cached_timings, const core::Profiler::Snapshot& timings,
	const render::RenderSettings& settings, const render::RenderPassFrameStatus& frame)
{
	for (const PassControls& pass : kPasses)
	{
		if (pass.pass == Pass::kPostprocess)
		{
			continue;
		}
		const std::span<const char* const> paths = getPassTimingPaths(pass, settings, frame);
		if (paths.empty())
		{
			continue;
		}

		PassMapGpuTiming& cached = cached_timings[static_cast<size_t>(pass.pass)];
		if (cached.primary_path != paths.front())
		{
			cached = {};
			cached.primary_path = paths.front();
		}
		uint64_t newest_frame = 0;
		float milliseconds = 0.0f;
		float average_milliseconds = 0.0f;
		uint32_t sample_count = 0;
		for (const char* path : paths)
		{
			const core::Profiler::Timing* sample = findGpuTiming(timings, path);
			if (!sample || sample->gpu_frame == 0 || sample->gpu_frame < newest_frame)
			{
				continue;
			}
			if (sample->gpu_frame > newest_frame)
			{
				newest_frame = sample->gpu_frame;
				milliseconds = 0.0f;
				average_milliseconds = 0.0f;
				sample_count = 0;
			}
			milliseconds += sample->statistics.getLatest();
			average_milliseconds += sample->statistics.getAverage();
			++sample_count;
		}
		if (newest_frame > cached.frame || (newest_frame == cached.frame && sample_count >= cached.sample_count))
		{
			cached.frame = newest_frame;
			cached.milliseconds = milliseconds;
			cached.average_milliseconds = average_milliseconds;
			cached.sample_count = sample_count;
		}
	}
}

#endif


#ifdef BOREAL_PROFILING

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


void drawBvhStats(render::IRenderer& renderer)
{
	const auto stats = renderer.getBvhStats();
	if (!stats)
	{
		ImGui::TextDisabled("Waiting for the shared Radeon Rays BVH.");
		return;
	}
	constexpr std::array names = { "Flat BVH", "Compressed BVH4", "Compressed Wide BLAS/TLAS" };
	const auto mode = static_cast<size_t>(stats->mode);
	ImGui::Text("%s | LOD%u", names[mode], stats->geometry_lod);
	ImGui::TextDisabled("Revision %llu", static_cast<unsigned long long>(stats->revision));
	ImGui::SeparatorText("Geometry");
	ImGui::Text("Triangles  %u", stats->triangles);
	if (stats->instance_count != 0)
	{
		ImGui::Text("BLAS  %u   Instances  %u", stats->blas_count, stats->instance_count);
		ImGui::Text("TLAS nodes  %llu", static_cast<unsigned long long>(stats->tlas_nodes));
	}
	ImGui::Text("Binary nodes  %llu", static_cast<unsigned long long>(stats->binary_nodes));
	ImGui::Text("Internal  %llu   Leaves  %llu", static_cast<unsigned long long>(stats->binary_nodes - stats->binary_leaves),
		static_cast<unsigned long long>(stats->binary_leaves));
	if (stats->wide_memory.buffer_bytes != 0)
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
	if (stats->alternate_roots != 0)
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
		row("Binary BVH", stats->binary_memory);
		row("Wide BVH", stats->wide_memory);
		row("Alternate TLAS", stats->alternate_tlas_memory);
		row("Instance / primitive remap", stats->remap_memory);
		ImGui::EndTable();
	}
	ImGui::Text("Build scratch (temporary)  %.2f MiB", stats->build_scratch.allocated_bytes / kBytesPerMiB);
	ImGui::TextWrapped("Active hierarchy GPU allocations, including retained binary fallback. "
		"Build scratch, retired hierarchies, ray buffers and surface shading data are excluded from the total.");
	ImGui::SeparatorText("Traversal");
	static bool sample_traversal = false;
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
		ImGui::TextDisabled("Waiting for Radeon Rays traces.");
		return;
	}

	static constexpr std::array labels{
		"Diffuse / Primary (shared)", "Diffuse / Primary (GI)", "Diffuse / Bounce", "Diffuse / Sky bounce",
		"Diffuse / Sun shadow", "Diffuse / Point shadow", "Specular / Primary", "Specular / Bounce", "Specular / Sun shadow",
		"Specular / Point shadow"
	};
	static_assert(labels.size() == static_cast<size_t>(render::ERayTraceStage::kCount));

	ImGui::TextDisabled("Radeon Rays | Frame %llu", static_cast<unsigned long long>(stats->frame));
	if (!ImGui::BeginTable("Radeon Rays counters", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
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
