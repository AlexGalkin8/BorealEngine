#include "passmap.hpp"
#include "frametimings.hpp"
#include <utility>
#include "graphinspection.hpp"
#include "passcontrols.hpp"
#include "passprofile.hpp"
#include "passsettings.hpp"
#include "widgets.hpp"
#include <engine/render/imguibackend.h>

#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <ranges>
#include <set>


namespace engine {
namespace {

using Graph = render::GraphRecording;
using Intervals = std::vector<std::pair<double, double>>;

enum Stage : size_t { Geometry, Shadows, Occlusion, Lighting, Diffuse, Specular, Composition, Post, Count };
constexpr const char* kStages[] = { "Geometry", "Shadows", "Ambient occlusion", "Direct lighting", "Indirect diffuse",
	"Indirect specular", "Composition", "Postprocess" };


Pass getOwner(const std::string& name, const render::PassMapFrameGraph& graph, const render::RenderPassFrameStatus& status)
{
	if (name == "Forward translucency") return Pass::kForwardTranslucency;
	if (name == "Postprocess") return Pass::kToneMapping;
	if (name == "Resolve output") return Pass::kPostprocess;
	if (name == "Ambient occlusion") return Pass::kSsao;
	if (name == "Build shadow draw commands") return Pass::kDirectionalShadows;
#ifdef BOREAL_PROFILING
	for (const auto& pass : kPasses)
	{
		if (pass.pass != Pass::kPostprocess && matchesGraphPass(pass, graph.settings, status, name)) return pass.pass;
	}
#endif
	for (const auto& pass : kPasses) if (name == pass.name) return pass.pass;
	if (name.starts_with("Diffuse ") || name.starts_with("Indirect Diffuse")) return Pass::kGlobalIllumination;
	if (name.starts_with("Specular ")) return Pass::kSoftwareSpecular;
	if (name.starts_with("CSM ") || name == "DirectionalShadow") return Pass::kDirectionalShadows;
	if (name.starts_with("PointShadow")) return Pass::kPointShadows;
	if (name == "DeferredLighting") return Pass::kDeferredLighting;
	if (name.starts_with("Exposure")) return Pass::kExposure;
	if (name.ends_with(" TAA")) return Pass::kTaa;
	return Pass::kCount;
}


Stage stageFor(Pass pass)
{
	switch (pass)
	{
	case Pass::kDirectionalShadows:
	case Pass::kPointShadows: return Shadows;
	case Pass::kSsao: return Occlusion;
	case Pass::kPointLightCulling:
	case Pass::kDeferredLighting: return Lighting;
	case Pass::kGlobalIllumination:
	case Pass::kSsgi:
	case Pass::kSoftwareGi: return Diffuse;
	case Pass::kSoftwareSpecular:
	case Pass::kSsr: return Specular;
	case Pass::kReflectionComposite:
	case Pass::kSky:
	case Pass::kForwardTranslucency: return Composition;
	case Pass::kTaa:
	case Pass::kExposure:
	case Pass::kToneMapping:
	case Pass::kPostprocess:
	case Pass::kFxaa: return Post;
	default: return Geometry;
	}
}


struct Card
{
	size_t node;
	Pass owner;
	Stage stage;
	size_t row;
	std::string key;
	std::string thread;
	double cpu = 0;
	double gpu = 0;
	ImVec2 pos{};
	std::vector<size_t> children;
	std::string group_key;
	bool mixed_queue = false;
};


struct Column
{
	size_t rows = 0;
	double gpu = 0;
	float left = 0;
};


struct Link
{
	struct Binding
	{
		const Graph::Access* writer;
		const Graph::Access* reader;

		bool operator==(const Binding&) const = default;
	};

	std::vector<Binding> bindings;
	bool sync = false;

	bool operator==(const Link&) const = default;
};


struct Map
{
	std::vector<Card> cards;
	std::array<Column, Count> columns{};
	std::map<std::pair<size_t, size_t>, Link> links;
	double duration = 0;
	size_t frames = 0;
	uint64_t latest = 0;
	double latest_gpu = 0;
};


double recordingTime(const Graph::Node& node)
{
	if (node.command_lists) return node.recording_ms;
	if (node.recordings.empty()) return 0;
	auto first = node.recordings.front().begin;
	auto last = node.recordings.front().end;
	for (const auto& lane : node.recordings)
	{
		first = std::min(first, lane.begin);
		last = std::max(last, lane.end);
	}
	return std::chrono::duration<double, std::milli>(last - first).count();
}


Map buildMap(const render::PassMapFrameGraph& graph, const render::RenderPassFrameStatus& status)
{
	const auto& frame = graph.recording;
	Map map;
	std::map<std::string_view, size_t> occurrences;
	std::vector<size_t> writers(frame.resources.size(), SIZE_MAX);
	std::vector<const Graph::Access*> writes(frame.resources.size());
	std::map<size_t, size_t> schedule;
	for (size_t i = 0; i < frame.nodes.size(); ++i)
	{
		const auto& node = frame.nodes[i];
		if (node.group) continue;
		const auto index = map.cards.size();
		const Pass method = getOwner(node.name, graph, status);
		const Pass owner = isGiPass(method) ? Pass::kGlobalIllumination : method;
		const Stage stage = stageFor(owner);
		std::set<std::string_view> threads;
		for (const auto& lane : node.recordings) threads.insert(lane.thread);
		auto thread = threads.empty() ? std::string("--") : threads.size() > 1 ?
			std::format("{} threads", threads.size()) : std::string(*threads.begin());
		if (thread == "Render Thread") thread = "Render";
		map.cards.push_back({ i, owner, stage, map.columns[stage].rows++, std::format("{}#{}", node.name, ++occurrences[node.name]),
			std::move(thread), recordingTime(node) });
		schedule[node.schedule_position + 1] = index;
		for (const auto& access : node.accesses)
		{
			auto& writer = writers[access.resource];
			if (access.read && writer != SIZE_MAX && writer != index)
				map.links[{ writer, index }].bindings.push_back({ writes[access.resource], &access });
			if (access.write)
			{
				writer = index;
				writes[access.resource] = &access;
			}
		}
		for (size_t q = 0; q < node.waits.size(); ++q)
		{
			const auto source = schedule.find(node.waits[q]);
			if (source != schedule.end() && source->second < index && q != static_cast<size_t>(node.queue))
				map.links[{ source->second, index }].sync = true;
		}
	}
	return map;
}


// Contract only contiguous runs. Merging two runs across a consumer could create a cycle.
Map groupPasses(const Map& source, const Graph& graph, const PassMapNavigation& nav)
{
	Map result;
	std::vector<size_t> visible(source.cards.size());
	for (size_t first = 0; first < source.cards.size();)
	{
		const auto& head = source.cards[first];
		size_t end = first + 1;
		while (head.owner != Pass::kCount && end < source.cards.size() && source.cards[end].owner == head.owner)
			++end;

		const bool grouped = end > first + 1;
		const bool collapsed = grouped && !nav.expanded.contains(head.key);
		for (size_t i = first; i < end; ++i)
		{
			const auto& item = source.cards[i];
			if (collapsed && i != first)
			{
				auto& parent = result.cards.back();
				visible[i] = visible[first];
				parent.children.push_back(item.node);
				parent.cpu += item.cpu;
				parent.mixed_queue |= graph.nodes[item.node].queue != graph.nodes[head.node].queue;
				if (parent.thread != item.thread) parent.thread = "Multiple";
				continue;
			}
			visible[i] = result.cards.size();
			auto& card = result.cards.emplace_back(item);
			card.row = result.columns[card.stage].rows++;
			if (grouped) card.group_key = head.key;
		}
		first = end;
	}
	for (const auto& [edge, link] : source.links)
	{
		const auto a = visible[edge.first], b = visible[edge.second];
		if (a == b) continue;
		auto& merged = result.links[{ a, b }];
		merged.sync |= link.sync;
		merged.bindings.insert(merged.bindings.end(), link.bindings.begin(), link.bindings.end());
	}
	return result;
}


std::string groupName(const Card& card, const std::string& first)
{
	if (card.owner == Pass::kGpuMeshCulling)
		return first.starts_with("GPU occlusion") ? "Occlusion culling" : "Mesh culling";
	if (card.stage == Diffuse)
		return first.ends_with("Primary Rays") ? "Diffuse primary" : "Diffuse lighting";
	if (card.owner == Pass::kSoftwareSpecular) return "Indirect specular";
	if (const auto* pass = findPassMapPass(card.owner)) return pass->name;
	return first;
}


// The union measures busy time within a stage. The frame itself spans first start to last end, including gaps.
double busyTime(Intervals& intervals)
{
	std::sort(intervals.begin(), intervals.end());
	double total = 0;
	double end = -INFINITY;
	for (const auto& [start, stop] : intervals)
	{
		total += std::max(0.0, stop - std::max(start, end));
		end = std::max(end, stop);
	}
	return total;
}


#ifdef BOREAL_PROFILING
void accumulate(Map& map, const Graph& live, const render::PassMapFrameGraph& sample)
{
	const auto& frame = sample.recording;
	if (!sample.gpu || !sample.gpu->tryRead() || !frame.list_timings || frame.nodes.size() != live.nodes.size()) return;
	for (size_t i = 0; i < frame.nodes.size(); ++i)
	{
		const auto& a = frame.nodes[i];
		const auto& b = live.nodes[i];
		if (a.name != b.name || a.queue != b.queue || a.group != b.group) return;
	}

	std::vector<Intervals> nodes(frame.nodes.size());
	std::array<Intervals, Count> stages;
	double first = INFINITY;
	double last = -INFINITY;
	bool calibrated = true;
	unsigned queues = 0;
	for (const auto& list : *frame.list_timings)
	{
		if (list.milliseconds < 0 || list.node >= nodes.size()) return;
		const double end = list.begin_ms + list.milliseconds;
		first = std::min(first, list.begin_ms);
		last = std::max(last, end);
		nodes[list.node].emplace_back(list.begin_ms, end);
		calibrated &= list.calibrated;
		queues |= 1u << static_cast<unsigned>(list.queue);
	}
	if (!(last > first) || (!calibrated && (queues & (queues - 1)))) return;
	for (const auto& card : map.cards)
	{
		if (nodes[card.node].empty()) return;
		for (const auto child : card.children) if (nodes[child].empty()) return;
	}
	for (auto& card : map.cards)
	{
		auto& intervals = nodes[card.node];
		if (!map.frames) card.cpu = 0;
		for (const auto child : card.children)
		{
			intervals.insert(intervals.end(), nodes[child].begin(), nodes[child].end());
			card.cpu += recordingTime(frame.nodes[child]);
		}
		auto& group = stages[card.stage];
		group.insert(group.end(), intervals.begin(), intervals.end());
		card.gpu += busyTime(intervals);
		card.cpu += recordingTime(frame.nodes[card.node]);
	}
	for (size_t i = 0; i < Count; ++i) map.columns[i].gpu += busyTime(stages[i]);
	map.duration += last - first;
	if (sample.frame_id >= map.latest)
	{
		map.latest = sample.frame_id;
		map.latest_gpu = last - first;
	}
	++map.frames;
}
#endif


ImVec4 heat(double ratio)
{
	if (ratio < 0) return ImVec4(.53f, .59f, .65f, 1);
	const ImVec4 cool(.475f, .737f, 1.f, 1);
	const ImVec4 warm(1.f, .737f, .388f, 1);
	const ImVec4 hot(1.f, .506f, .486f, 1);
	const float t = std::clamp(float((ratio - (ratio < .35 ? .15 : .35)) / .20), 0.f, 1.f);
	const float blend = t * t * (3 - 2 * t);
	return ratio < .35 ? ImLerp(cool, warm, blend) : ImLerp(warm, hot, blend);
}


void drawRecording(const Graph::Node& node, const Graph& graph, uint64_t frame)
{
	ImGui::SeparatorText(std::format("CPU recording   /   {}   /   #{}", node.name, frame).c_str());
	const auto& lanes = node.recordings;
	if (lanes.size() < 2)
	{
		if (lanes.empty()) ImGui::TextDisabled("No thread samples");
		else ImGui::Text("%s    %.3f ms", lanes.front().thread.c_str(), recordingTime(node));
	}
	else
	{
		auto first = lanes.front().begin;
		auto last = lanes.front().end;
		for (const auto& lane : lanes)
		{
			first = std::min(first, lane.begin);
			last = std::max(last, lane.end);
		}
		const auto ms = [](auto duration) { return std::chrono::duration<double, std::milli>(duration).count(); };
		const auto span = std::max(.000001, ms(last-first));
		ImGui::Text("Recording span  %.3f ms    /    %zu command lists", recordingTime(node), node.command_lists ? node.command_lists : lanes.size());
		if (ImGui::BeginTable("Recording lanes", 3, ImGuiTableFlags_RowBg))
		{
			ImGui::TableSetupColumn("Thread", ImGuiTableColumnFlags_WidthFixed, 145);
			ImGui::TableSetupColumn("Concurrent recording", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Time (ms)", ImGuiTableColumnFlags_WidthFixed, 80);
			ImGui::TableHeadersRow();
			for (const auto& lane : lanes)
			{
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(lane.thread.c_str());
				ImGui::TableNextColumn();
				const ImVec2 pos = ImGui::GetCursorScreenPos();
				const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
				const float x = pos.x + width*float(ms(lane.begin-first)/span);
				const float end = pos.x + width*float(ms(lane.end-first)/span);
				ImGui::GetWindowDrawList()->AddRectFilled({ x, pos.y+3 }, { std::max(end,x+1), pos.y+ImGui::GetFontSize()-3 },
					IM_COL32(104,184,239,255), 2);
				ImGui::Dummy({ width, ImGui::GetFontSize() });
				ImGui::SetItemTooltip("Start +%.3f ms    End +%.3f ms", ms(lane.begin-first), ms(lane.end-first));
				ImGui::TableNextColumn();
				ImGui::Text("%.3f", ms(lane.end-lane.begin));
			}
			ImGui::EndTable();
		}
	}
	for (size_t i = 0; i < node.waits.size(); ++i)
	{
		if (!node.waits[i]) continue;
		const auto source = std::ranges::find_if(graph.nodes, [&](const auto& n)
		{
			return n.schedule_position + 1 == node.waits[i] && static_cast<size_t>(n.queue) == i;
		});
		ImGui::TextDisabled("%s queue waits for %s / %s", kGraphQueues[static_cast<size_t>(node.queue)],
			kGraphQueues[i], source != graph.nodes.end() ? source->name.c_str() : "Fence");
	}
}



#ifdef BOREAL_PROFILING
struct TimingSample
{
	InspectionFrame snapshot;
	double total = 0;
	std::vector<double> stages;
};


TimingSample measure(const Graph& live, const std::vector<size_t>& nodes, const InspectionFrame& snapshot, bool cpu)
{
	const auto& graph = snapshot->graph.recording;
	TimingSample sample{ snapshot };
	Intervals combined;
	uint32_t queues = 0;
	bool calibrated = true;
	if (!cpu && (!snapshot->graph.gpu || !snapshot->graph.gpu->tryRead() || !graph.list_timings)) return {};
	for (const auto index : nodes)
	{
		if (index >= graph.nodes.size()) return {};
		const auto& node = graph.nodes[index];
		if (node.name != live.nodes[index].name || node.queue != live.nodes[index].queue || node.group) return {};
		if (cpu)
		{
			if (node.recordings.empty() && !node.command_lists) return {};
			sample.stages.push_back(recordingTime(node));
			sample.total += sample.stages.back();
			continue;
		}
		Intervals intervals;
		for (const auto& list : *graph.list_timings)
		{
			if (list.node != index) continue;
			if (list.milliseconds < 0) return {};
			queues |= 1u << static_cast<unsigned>(list.queue);
			calibrated &= list.calibrated;
			intervals.emplace_back(list.begin_ms, list.begin_ms + list.milliseconds);
		}
		if (intervals.empty()) return {};
		sample.stages.push_back(busyTime(intervals));
		combined.insert(combined.end(), intervals.begin(), intervals.end());
	}
	if (!calibrated && (queues & (queues - 1))) return {};
	if (!cpu) sample.total = busyTime(combined);
	return sample;
}


struct TimingRange
{
	int seconds;
	int interval_ms;

	int count() const { return seconds * 1000 / interval_ms; }
};

constexpr int kFrameCounts[] = { 30, 60, 120, 300, 600, 1200 };
constexpr TimingRange kTimingRanges[] = { {5, 100}, {10, 200}, {30, 250}, {60, 500} };


void updateTimingPlot(PassTimingHistory& plot, const std::vector<TimingSample>& samples)
{
	for (const auto& sample : samples)
	{
		const auto& frame = *sample.snapshot;
		if (frame.graph.frame_id <= plot.last_frame) continue;
		plot.last_frame = frame.graph.frame_id;
		const double ms = std::chrono::duration<double, std::milli>(frame.captured.time_since_epoch()).count();
		// Preserve gaps when the pass did not run. Each frame shares its snapshot with any time peaks.
		const auto& snapshot = sample.snapshot;
		auto& frames = plot.frames;
		const auto id = int64_t(plot.last_frame);
		frames.position = double(id);
		while (!frames.buckets.empty() && frames.buckets.front().interval <= id - kFrameCounts[plot.frame_range])
			frames.buckets.pop_front();
		auto& point = frames.buckets.emplace_back();
		point.interval = id;
		point.sum = point.peak = sample.total;
		point.minimum = float(sample.total);
		point.values.push_back(point.minimum);
		point.peak_frame = snapshot;
		for (size_t i = 0; i < plot.windows.size(); ++i)
		{
			const auto range = kTimingRanges[i];
			auto& window = plot.windows[i];
			window.position = ms / range.interval_ms;
			const auto interval = int64_t(window.position);
			auto& buckets = window.buckets;
			while (!buckets.empty() && buckets.front().interval <= interval - range.count())
				buckets.pop_front();
			if (buckets.empty() || buckets.back().interval != interval)
				buckets.emplace_back().interval = interval;
			auto& bucket = buckets.back();
			const auto value = float(sample.total);
			bucket.minimum = bucket.values.empty() ? value : std::min(value, bucket.minimum);
			bucket.values.push_back(value);
			bucket.sum += sample.total;
			if (sample.total > bucket.peak)
			{
				bucket.peak = sample.total;
				bucket.peak_frame = snapshot;
			}
		}
	}
}


void timingControls(PassTimingHistory& plot)
{
	int axis = plot.by_frame ? 0 : 1;
	ImGui::SetNextItemWidth(100);
	if (ImGui::Combo("##Axis", &axis, "Frames\0Time\0"))
	{
		plot.by_frame = axis == 0;
		plot.paused.reset();
		if (!plot.fixed_scale) plot.scale = 0;
	}
	ImGui::SameLine();
	ImGui::SetNextItemWidth(plot.by_frame ? 142.f : 84.f);
	const bool changed = plot.by_frame ?
		ImGui::Combo("##Frames", &plot.frame_range, "30 frames\0" "60 frames\0" "120 frames\0" "300 frames\0" "600 frames\0" "1200 frames\0") :
		ImGui::Combo("##Range", &plot.range, "5 s\0" "10 s\0" "30 s\0" "60 s\0");
	if (changed) plot.paused.reset();
	ImGui::SameLine();
	int mode = plot.fixed_scale ? 1 : 0;
	ImGui::SetNextItemWidth(134);
	if (ImGui::Combo("##Scale", &mode, "Auto Scale\0Fixed Scale\0"))
		plot.fixed_scale = mode == 1;
	if (plot.fixed_scale)
	{
		ImGui::SameLine();
		ImGui::SetNextItemWidth(102);
		ImGui::DragFloat("##Max", &plot.scale, std::max(.001f, plot.scale * .005f), .001f, 10000.f, "%.3f ms", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Upper limit. Peaks above it are marked at the top.");
	}
	ImGui::SameLine();
	if (plot.by_frame) ImGui::TextColored({ .45f,.74f,1.f,1.f }, "Per frame");
	else
	{
		ImGui::TextColored({ .45f,.74f,1.f,1.f }, "Avg %d ms", kTimingRanges[plot.range].interval_ms);
		ImGui::SameLine();
		ImGui::TextColored({ .48f,.65f,.8f,1.f }, "Min-Max");
	}
	ImGui::SameLine();
	ImGui::TextColored({ .42f,.87f,.73f,1.f }, "-- P95");
}


void updateTimingScale(PassTimingHistory& plot, float peak, float delta)
{
	if (plot.fixed_scale && plot.scale > 0) return;
	const float required = std::max(.001f, peak);
	const float target = std::exp2(std::ceil(std::log2(required * 1.1f) * 2.f) * .5f);
	if (required > plot.scale) plot.scale = target;
	else if (target < plot.scale * .85f)
		plot.scale += (target - plot.scale) * (1.f - std::exp(-delta / 2.f));
}


InspectionFrame drawTimingPlot(PassTimingHistory& plot, bool frozen, std::vector<float>& history)
{
	timingControls(plot);
	const auto range = kTimingRanges[plot.range];
	const ImVec2 start = ImGui::GetCursorScreenPos();
	const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
	const float line_height = ImGui::GetTextLineHeight();
	const float top = start.y + std::max(12.f, line_height * .5f);
	const float bottom = top + std::max(110.f, 4.f * ImGui::GetTextLineHeightWithSpacing());
	const float height = bottom - start.y + line_height + 10.f;
	const float right = start.x + width - ImGui::CalcTextSize("0f").x * .5f - 6.f;
	const float left = std::min(start.x + ImGui::CalcTextSize("10000.000").x + 12.f, right - 1.f);
	const int frame_count = kFrameCounts[plot.frame_range];
	const float pitch = (right-left) / (plot.by_frame ? frame_count : range.count());
	ImGui::InvisibleButton("##History", { width, height });
	const bool hover = ImGui::IsItemHovered();
	const auto& live = plot.by_frame ? plot.frames : plot.windows[plot.range];
	if (hover && !plot.paused) plot.paused = live;
	if (!hover && !frozen) plot.paused.reset();
	const auto& view = plot.paused ? *plot.paused : live;
	const auto& buckets = view.buckets;
	const auto first = plot.by_frame ? std::ranges::lower_bound(buckets, int64_t(view.position) - frame_count + 1, {}, &PassTimingBucket::interval) : buckets.begin();
	const auto visible = std::ranges::subrange(first, buckets.end());
	const auto& peak = *std::ranges::max_element(visible, {}, &PassTimingBucket::peak);
	for (const auto& bucket : visible)
		history.insert(history.end(), bucket.values.begin(), bucket.values.end());
	std::sort(history.begin(), history.end());
	const auto p95 = history[(history.size()*95-1)/100];
	if ((!hover && !frozen) || plot.scale == 0)
		updateTimingScale(plot, float(peak.peak), ImGui::GetIO().DeltaTime);

	auto& draw = *ImGui::GetWindowDrawList();
	draw.AddRectFilled(start, { start.x + width, start.y + height }, IM_COL32(16,23,30,255), 4);
	const auto y = [&](double ms) { return bottom - (bottom-top) * std::min(1.f, float(ms / plot.scale)); };
	for (int i = 0; i <= 4; ++i)
	{
		const float tick = plot.scale * i / 4;
		draw.AddLine({ left, y(tick) }, { right, y(tick) }, IM_COL32(48,65,82,255));
		draw.AddText({ start.x+6, y(tick)-ImGui::GetFontSize()*.5f }, IM_COL32(162,182,201,255),
			std::format("{:.3f}", tick).c_str());
	}
	const int divisions = width < 420.f * ImGui::GetIO().FontGlobalScale ? 1 : plot.by_frame || range.seconds <= 10 ? 5 : 6;
	for (int i = 0; i <= divisions; ++i)
	{
		const float x = right - (right-left) * i / divisions;
		const auto label = plot.by_frame ? std::format("{}f", -frame_count*i/divisions) :
			std::format("{}s", -range.seconds*i/divisions);
		draw.AddLine({ x, top }, { x, bottom }, IM_COL32(40,54,70,255));
		draw.AddText({ x-ImGui::CalcTextSize(label.c_str()).x*.5f, bottom+4 }, IM_COL32(162,182,201,255), label.c_str());
	}

	const auto x = [&](const PassTimingBucket& b) { return right - pitch * float(std::max(0., view.position - b.interval - (plot.by_frame ? 0 : 1))); };
	const auto mean = [](const PassTimingBucket& b) { return b.sum / b.values.size(); };
	const PassTimingBucket* selected = nullptr;
	float distance = pitch * .5f;
	const PassTimingBucket* previous = nullptr;
	for (const auto& b : visible)
	{
		const float px = x(b);
		const float dx = std::abs(ImGui::GetMousePos().x - px);
		// When several frames land on one screen pixel, prefer its most expensive frame.
		const bool same_pixel = plot.by_frame && pitch < 1.f && std::round(px) == std::round(ImGui::GetMousePos().x);
		if (hover && (pitch < 1.f && plot.by_frame ? same_pixel && (!selected || b.peak > selected->peak) : dx <= distance))
		{
			selected = &b;
			distance = dx;
		}
		if (previous && b.interval == previous->interval + 1)
		{
			const float prev = x(*previous);
			if (!plot.by_frame)
				draw.AddQuadFilled({ prev,y(previous->peak) }, { px,y(b.peak) }, { px,y(b.minimum) },
					{ prev,y(previous->minimum) }, IM_COL32(94,168,234,64));
			draw.AddLine({ prev,y(mean(*previous)) }, { px,y(mean(b)) }, IM_COL32(113,188,253,255), 2.f);
		}
		else draw.AddCircleFilled({ px,y(mean(b)) }, 2.f, IM_COL32(113,188,253,255));
		if (b.peak > plot.scale) draw.AddCircleFilled({ px,top }, 2.f, IM_COL32(255,175,98,255));
		previous = &b;
	}
	if (p95 <= plot.scale)
		for (float px = left; px < right; px += 10)
			draw.AddLine({ px,y(p95) }, { std::min(px+5,right),y(p95) }, IM_COL32(107,222,186,220));
	draw.AddCircleFilled({ x(peak),y(peak.peak) }, 4.f, IM_COL32(255,175,98,255));
	InspectionFrame pick;
	if (selected)
	{
		const auto& b = *selected;
		draw.AddLine({ x(b),top }, { x(b),bottom }, IM_COL32(215,232,255,166));
		draw.AddCircleFilled({ x(b),y(mean(b)) }, 4.f, IM_COL32(215,232,255,255));
		const auto id = static_cast<unsigned long long>(b.peak_frame->graph.frame_id);
		if (plot.by_frame)
			ImGui::SetTooltip("Frame #%llu    %.3f ms\nClick to freeze this frame", id, b.peak);
		else
			ImGui::SetTooltip("Paused   /   %zu frames\nMin %.3f   Avg %.3f   Max %.3f ms\nClick to freeze peak #%llu",
				b.values.size(), b.minimum, mean(b), b.peak, id);
		if (ImGui::IsItemClicked()) pick = b.peak_frame;
	}
	if (ImGui::Button("Peak")) pick = peak.peak_frame;
	ImGui::SameLine();
	ImGui::Text("Peak %.3f ms    P95 %.3f ms", peak.peak, p95);
	return pick;
}


void drawTimings(const Card& card, const Graph& graph, const Graph::Node& selected, PassMapFrameState& state,
	DebugWindowState& options, InspectionFrame& freeze, bool& resume_live)
{
	auto& plot = *options.plot;
	bool cpu = options.cpu_recording;
	if (ImGui::RadioButton("GPU execution", !cpu)) cpu = false;
	ImGui::SameLine();
	if (ImGui::RadioButton("CPU recording", cpu)) cpu = true;
	if (options.cpu_recording != cpu) ImGui::MarkIniSettingsDirty();
	options.cpu_recording = cpu;
	ImGui::SameLine();
	ImGui::TextDisabled("%s", cpu ? "Sum of pass recording spans" : "Overlapping GPU intervals counted once");

	std::vector<size_t> nodes{ card.node };
	nodes.insert(nodes.end(), card.children.begin(), card.children.end());
	std::vector<TimingSample> samples;
	std::vector<float> history;
	const auto append = [&](const InspectionFrame& snapshot)
	{
		if (state.frozen && snapshot->graph.frame_id >= state.frozen->graph.frame_id) return;
		auto sample = measure(graph, nodes, snapshot, cpu);
		if (!sample.snapshot) return;

		samples.push_back(std::move(sample));
	};
	for (const auto& item : state.history) append(item);
	if (state.frozen)
	{
		auto frozen = measure(graph, nodes, state.frozen, cpu);
		if (!frozen.snapshot)
		{
			ImGui::TextDisabled("No matching timings for the frozen frame.");
			return;
		}

		samples.push_back(std::move(frozen));
	}
	if (samples.empty())
	{
		ImGui::TextDisabled("Waiting for completed %s timings.", cpu ? "CPU" : "GPU");
		return;
	}
	const auto& latest = samples.back();
	auto identity = std::format("{}:{}", card.key, cpu);
	for (const auto index : nodes) identity += std::format("/{}:{}", graph.nodes[index].name, int(graph.nodes[index].queue));
	if (plot.key != identity)
	{
		const bool by_frame = plot.by_frame;
		const int frame_range = plot.frame_range;
		const int range = plot.range;
		const bool fixed = plot.fixed_scale;
		const float scale = plot.scale;
		plot = {};
		plot.by_frame = by_frame;
		plot.frame_range = frame_range;
		plot.range = range;
		plot.fixed_scale = fixed;
		if (fixed) plot.scale = scale;
		plot.key = std::move(identity);
	}
	updateTimingPlot(plot, samples);
	const size_t window = state.frozen ? 1 : std::min<size_t>(16, samples.size());
	double average = 0;
	std::vector<double> costs(nodes.size());
	for (size_t i = samples.size()-window; i < samples.size(); ++i)
	{
		average += samples[i].total / window;
		for (size_t j = 0; j < costs.size(); ++j) costs[j] += samples[i].stages[j] / window;
	}
	const auto frame_id = static_cast<unsigned long long>(latest.snapshot->graph.frame_id);
	ImGui::TextColored({ .55f,.8f,1.f,1.f }, "%s #%llu   %.3f ms", state.frozen ? "Frozen" : "Latest", frame_id, latest.total);
	const InspectionFrame pick = drawTimingPlot(plot, state.frozen != nullptr, history);
	ImGui::SameLine();
	const bool resume = state.frozen && ImGui::Button("Resume live");
	if (state.frozen) ImGui::SameLine();
	if (ImGui::Button("Set A")) state.baseline = latest.snapshot;
	if (state.baseline)
	{
		ImGui::SameLine();
		if (ImGui::Button("Clear A")) state.baseline.reset();
	}
	const auto baseline = state.baseline ? measure(graph, nodes, state.baseline, cpu) : TimingSample{};
	const bool compare = baseline.snapshot != nullptr;
	if (compare)
		ImGui::Text("A #%llu   %.3f ms    B #%llu   %.3f ms    Delta %+.3f ms",
			static_cast<unsigned long long>(baseline.snapshot->graph.frame_id), baseline.total, frame_id, latest.total, latest.total-baseline.total);
	else if (state.baseline) ImGui::TextDisabled("A has no matching pass layout or timings.");
	if (nodes.size() == 1)
	{
		ImGui::SeparatorText(std::format("Pass statistics   /   {} frames", history.size()).c_str());
		double total = 0;
		for (const auto value : history) total += value;
		if (ImGui::BeginTable("Pass statistics", 4, ImGuiTableFlags_RowBg))
		{
			const auto metric = [](const char* label, double value)
			{
				ImGui::TableNextColumn();
				ImGui::TextDisabled("%s", label);
				ImGui::Text("%.3f ms", value);
			};
			metric("Minimum", history.front());
			metric("Average", total/history.size());
			metric("Median", (history[history.size()/2]+history[(history.size()-1)/2])*.5);
			metric("Peak - min", history.back()-history.front());
			ImGui::EndTable();
		}
	}
	else
	{
		ImGui::SeparatorText(compare ? "Stages   /   Frame comparison" : state.frozen ? "Stages   /   Frozen frame" :
			std::format("Stages   /   Average of {} frames", window).c_str());
		if (ImGui::BeginTable("Stage costs", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
		{
			ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthStretch, 2.5f);
			ImGui::TableSetupColumn(compare ? "A (ms)" : "Cost", ImGuiTableColumnFlags_WidthStretch, 1.5f);
			ImGui::TableSetupColumn(compare ? "B (ms)" : "Time (ms)");
			ImGui::TableSetupColumn(compare ? "Delta (ms)" : "Share");
			ImGui::TableHeadersRow();
			for (size_t i = 0; i < nodes.size(); ++i)
			{
				const auto& node = graph.nodes[nodes[i]];
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				if (&node == &selected) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(33,58,83,255));
				ImGui::TextUnformatted(node.name.c_str());
				ImGui::SetItemTooltip("%s / %s", kGraphQueues[static_cast<size_t>(node.queue)], node.name.c_str());
				ImGui::TableNextColumn();
				const double share = average > 0 ? costs[i]/average : 0;
				if (compare) ImGui::Text("%.3f", baseline.stages[i]);
				else
				{
					ImGui::PushStyleColor(ImGuiCol_PlotHistogram, heat(share));
					ImGui::ProgressBar(float(share), { -1, ImGui::GetTextLineHeight() }, "");
					ImGui::PopStyleColor();
				}
				ImGui::TableNextColumn();
				ImGui::Text("%.3f", compare ? latest.stages[i] : costs[i]);
				ImGui::TableNextColumn();
				if (compare)
				{
					const double delta = latest.stages[i]-baseline.stages[i];
					ImGui::TextColored(delta > 0 ? ImVec4(1,.65f,.45f,1) : ImVec4(.45f,.85f,.7f,1), "%+.3f", delta);
				}
				else ImGui::Text("%.1f%%", 100*share);
			}
			ImGui::EndTable();
		}
	}
	const auto& recording = latest.snapshot->graph.recording;
	drawRecording(recording.nodes[size_t(&selected - graph.nodes.data())], recording, frame_id);
	// Delay changes until all references into the previous snapshot have been consumed.
	if (resume) resume_live = true;
	else if (pick) freeze = pick;
}


#endif

struct Inspection
{
	scene::Scene& scene;
	render::IRenderer& renderer;
	RenderQualityPreferences& preferences;
	PassMapFrameState& state;
	const Graph& graph;
	const Map& map;
	bool detailed;
	DebugFrameTimings timings{};
	InspectionFrame freeze;
	bool resume = false;
};


void inspect(Inspection& view, DebugWindowState& window, const PassControls* pass, const Card* card, bool focus)
{
	const auto& graph = view.graph;
	const auto& map = view.map;
	auto& state = view.state;
	const ImGuiViewport& viewport = *ImGui::GetMainViewport();
	const ImVec2 size = viewport.WorkSize;
	ImGui::SetNextWindowPos(viewport.GetWorkCenter(), ImGuiCond_FirstUseEver, { .5f, .5f });
	ImGui::SetNextWindowSize({ std::min(940.f, size.x*.88f), std::min(560.f, size.y*.9f) }, ImGuiCond_FirstUseEver);
	if (focus)
	{
		ImGui::SetNextWindowFocus();
		ImGui::SetNextWindowCollapsed(false);
	}
	ImGui::SetNextWindowSizeConstraints({ std::min(520.f * ImGui::GetIO().FontGlobalScale, size.x), std::min(240.f, size.y) }, size);
	const auto title = pass ? std::string(pass->name) : graph.nodes[card->node].name + "###Graph node inspector";
	bool internal_open = true;
	const bool visible = pass ? beginPinnableWindow(title.c_str(), window.open, window.pinned, ImGuiWindowFlags_HorizontalScrollbar) :
		ImGui::Begin(title.c_str(), &internal_open);
	if (!internal_open) window.selected_node.clear();
	if (!visible)
	{
		ImGui::End();
		return;
	}

	const auto* selected = card ? &graph.nodes[card->node] : nullptr;
	if (card)
	{
		ImGui::TextColored({ .56f,.8f,1.f,1.f }, "%s", kStages[card->stage]);
		ImGui::SameLine();
		ImGui::TextDisabled(" /  %s queue  /  %s", card->mixed_queue ? "Mixed" :
			kGraphQueues[static_cast<size_t>(selected->queue)], card->thread.c_str());
		if (map.frames)
		{
			if (ImGui::GetContentRegionAvail().x > 0 && ImGui::GetItemRectMax().x + 200 < ImGui::GetWindowPos().x + ImGui::GetWindowWidth())
				ImGui::SameLine();
			ImGui::TextColored(heat(card->gpu / map.duration), "GPU %.3f ms   %.1f%%", card->gpu / map.frames,
				100 * card->gpu / map.duration);
		}
	}
	else ImGui::TextDisabled("No recorded commands for this pass in the selected frame.");

	if (card && !card->children.empty())
	{
		const auto member = [&](int i) { return &graph.nodes[i ? card->children[i-1] : card->node]; };
		const int current = std::clamp(window.child, 0, int(card->children.size()));
		selected = member(current);
		ImGui::SetNextItemWidth(-1);
		if (ImGui::BeginCombo("##Internal pass", selected->name.c_str()))
		{
			for (int i = 0; i <= int(card->children.size()); ++i)
			{
				ImGui::PushID(i);
				if (ImGui::Selectable(member(i)->name.c_str(), i == current))
				{
					selected = member(i);
					window.child = i;
					ImGui::MarkIniSettingsDirty();
				}
				ImGui::PopID();
			}
			ImGui::EndCombo();
		}
	}
	if (ImGui::BeginTabBar("Node", ImGuiTabBarFlags_DrawSelectedOverline))
	{
		if (window.beginTab("Settings"))
		{
			if (pass) drawGraphSettings(*pass, view.scene, view.renderer, window.advanced_settings, view.preferences);
			else ImGui::TextDisabled("No editable parameters for this internal pass.");
			ImGui::EndTabItem();
		}
		if (window.beginTab("Shaders"))
		{
			const auto& sample = state.frozen ? state.frozen->graph : view.renderer.getPassMapFrameGraph();
			drawGraphShaders(graph, selected ? nullptr : pass, sample.settings,
				state.frozen ? state.frozen->statuses : view.renderer.getPassFrameStatus(), selected, window);
			ImGui::EndTabItem();
		}
		if (window.beginTab("Timings"))
		{
#ifdef BOREAL_PROFILING
			if (card && (view.detailed || state.frozen))
			{
				if (!window.plot)
				{
					window.plot = std::make_unique<PassTimingHistory>();
					static_cast<PassTimingOptions&>(*window.plot) = window.timing;
				}
				drawTimings(*card, graph, *selected, state, window, view.freeze, view.resume);
				const auto& next = *window.plot;
				const auto& old = window.timing;
				if (old.by_frame != next.by_frame || old.frame_range != next.frame_range || old.range != next.range ||
					old.fixed_scale != next.fixed_scale || (next.fixed_scale && old.scale != next.scale))
					ImGui::MarkIniSettingsDirty();
				window.timing = next;
			}
			else if (!view.detailed) ImGui::TextDisabled("Detailed timing collection is off.");
			if (pass && ImGui::CollapsingHeader("GPU zones"))
				drawPassProfile(*pass, view.renderer, view.timings.get(), view.detailed, state.frozen ? &*state.frozen : nullptr);
#else
			const auto& recording = state.frozen ? state.frozen->graph : view.renderer.getPassMapFrameGraph();
			if (selected) drawRecording(*selected, graph, recording.frame_id);
#endif
			ImGui::EndTabItem();
		}
		if (window.beginTab("Resources"))
		{
			if (selected) drawGraphResources(graph, *selected, view.renderer, state.frozen != nullptr, window);
			else ImGui::TextDisabled("No resource bindings in this frame.");
			ImGui::EndTabItem();
		}
		const bool diffuse = pass && pass->pass == Pass::kGlobalIllumination;
		if ((diffuse || (pass && pass->pass == Pass::kSoftwareSpecular)) && window.beginTab("BVH"))
		{
			const bool previous = window.sample_traversal;
			drawBvhStats(view.renderer, window.sample_traversal);
			if (previous != window.sample_traversal) ImGui::MarkIniSettingsDirty();
			ImGui::EndTabItem();
		}
		if (diffuse && window.beginTab("Rays"))
		{
			drawGiRayStats(view.renderer);
			ImGui::EndTabItem();
		}
		ImGui::EndTabBar();
	}
	ImGui::End();
}



constexpr float kWidth = 174;
constexpr float kHeight = 112;
constexpr float kFirstRow = 104;
constexpr float kStepX = kWidth + 46;
constexpr float kStepY = kHeight + 32;


struct Wire
{
	size_t from, to;
	const Link* link;
	std::vector<ImVec2> points;
	ImU32 color;
};


float wireDistance(const Wire& wire, ImVec2 mouse)
{
	float distance = FLT_MAX;
	for (size_t i = 1; i < wire.points.size(); ++i)
	{
		const auto p = ImLineClosestPoint(wire.points[i-1], wire.points[i], mouse);
		distance = std::min(distance, std::hypot(mouse.x-p.x, mouse.y-p.y));
	}
	return distance;
}


void wireDetails(const Wire& wire, const Map& map, const Graph& graph, bool preview)
{
	const auto describe = [&](size_t index)
	{
		const auto& card = map.cards[index];
		const auto& node = graph.nodes[card.node];
		return std::format("{}  ({})", card.children.empty() ? node.name : groupName(card, node.name),
			card.mixed_queue ? "Mixed" : kGraphQueues[size_t(node.queue)]);
	};
	ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(wire.color), "%s  ->  %s",
		describe(wire.from).c_str(), describe(wire.to).c_str());
	if (wire.link->sync) ImGui::TextColored({1.f,.8f,.48f,1.f}, "Sync   /   Signal -> Wait");
	std::set<size_t> shown;
	for (const auto& binding : wire.link->bindings)
	{
		const size_t id = binding.reader->resource;
		if (shown.insert(id).second && (!preview || shown.size() <= 4))
			drawGraphLinkResource(graph.resources[id], *binding.writer, *binding.reader);
	}
	if (preview && shown.size() > 4) ImGui::TextDisabled("+%zu more   /   Click to inspect all", shown.size()-4);
}


std::string portName(const Link& link, const Graph& graph)
{
	std::set<size_t> ids;
	std::string name;
	for (const auto& binding : link.bindings)
	{
		const auto id = binding.reader->resource;
		if (ids.insert(id).second && name.empty()) name = graph.resources[id].name;
	}
	if (ids.size() > 1) name += std::format(" +{}", ids.size()-1);
	return name.empty() ? "Sync" : name;
}


void drawPort(ImDrawList& draw, ImVec2 center, ImU32 color, float radius, ImFont* font, size_t number)
{
	constexpr ImU32 background = IM_COL32(13,22,31,255);
	draw.AddCircleFilled(center, radius+1, background);
	draw.AddCircleFilled(center, radius, color);
	if (number && radius >= 8.f)
	{
		const auto text = std::to_string(number);
		const float pixels = number < 10 ? 15.f : 13.f;
		const auto size = font->CalcTextSizeA(pixels, FLT_MAX, 0, text.c_str());
		draw.AddText(font, pixels, { std::round(center.x-size.x*.5f), std::round(center.y-size.y*.5f) }, background, text.c_str());
	}
	else draw.AddCircleFilled(center, radius*.55f, background);
}


// Keep the port list at screen resolution even when the graph is zoomed out.
void drawPorts(ImDrawList& draw, const std::vector<Wire>& wires, const Map& map, const Graph& graph,
	const GraphFonts& fonts, size_t focus, bool show_names, float zoom, const Wire* hit)
{
	const bool numbered = show_names && !hit && focus != SIZE_MAX;
	size_t inputs = 0;
	for (const auto& wire : wires)
		if (wire.to == focus) ++inputs;
	const size_t outputs = wires.size()-inputs;
	const float radius = std::clamp(5.f*zoom, 3.f, 7.f);
	for (size_t i = 0; i < wires.size(); ++i)
	{
		const auto& wire = wires[i];
		const auto source = wire.points.front();
		const auto target = wire.points.back();
		const bool input = wire.to == focus;
		const bool show_id = numbered && zoom >= .24f;
		drawPort(draw, source, wire.color, show_id && input ? 9.f : radius, fonts.emphasis, show_id ? i+1 : 0);
		drawPort(draw, target, wire.color, show_id && !input ? 9.f : radius, fonts.emphasis, show_id ? i+1 : 0);
	}
	if (!numbered || wires.empty()) return;

	const ImRect clip(draw.GetClipRectMin(), draw.GetClipRectMax());
	const float width = clip.GetWidth()-12;
	if (width < 100 || clip.GetHeight() < 70) return;
	const auto& card = map.cards[focus];
	const float center = card.pos.x + kWidth*zoom*.5f;
	const float above = card.pos.y - clip.Min.y;
	const float below = clip.Max.y - card.pos.y - kHeight*zoom;
	const float space = std::max(above, below);
	const size_t max_columns = std::max(1, int(width/209.f));
	const bool split = inputs && outputs && max_columns >= 2;
	const bool compact = below < 44.f + 21.f*(split ? std::max(inputs,outputs) : wires.size());
	const size_t columns = compact ? std::min(max_columns,wires.size()) : split ? 2 : 1;
	const size_t rows = compact ? (wires.size()+columns-1)/columns : split ? std::max(inputs,outputs) : wires.size();
	const float column_width = std::min(width/columns, compact ? 216.f : 239.f);
	const float height = (compact ? 6.f : 32.f) + 21.f*rows;
	const float left = std::clamp(center-column_width*columns*.5f, clip.Min.x+5, clip.Max.x-column_width*columns-5);
	const float top = below >= height+6 || below >= above ? card.pos.y+kHeight*zoom+5 : card.pos.y-height-5;
	// Use a separate tooltip for dense fan-outs that cannot fit above or below the card.
	const bool popup = space < height+6;
	if (popup)
	{
		ImGui::SetNextWindowBgAlpha(1.f);
		ImGui::BeginTooltip();
	}
	const ImVec2 origin = popup ? ImGui::GetCursorScreenPos() : ImVec2(left,top);
	auto& panel = popup ? *ImGui::GetWindowDrawList() : draw;
	const ImVec2 end(origin.x+column_width*columns,origin.y+height);
	panel.AddRectFilled(origin,end,IM_COL32(15,24,33,255),5.f);
	panel.AddRect(origin,end,IM_COL32(73,96,117,255),5.f);
	constexpr ImU32 blue = IM_COL32(112,189,255,255);
	constexpr ImU32 green = IM_COL32(101,219,172,255);
	if (!compact)
		panel.AddText(fonts.title,16,{origin.x+10,origin.y+5},inputs ? blue : green,
			split || !outputs ? "Inputs" : !inputs ? "Outputs" : "Inputs / Outputs");
	if (split && !compact)
	{
		const float divider = origin.x+column_width;
		panel.AddLine({divider,origin.y+6},{divider,end.y-6},IM_COL32(55,74,91,255));
		panel.AddText(fonts.title,16,{divider+10,origin.y+5},green,"Outputs");
	}
	for (size_t i = 0; i < wires.size(); ++i)
	{
		const auto& wire = wires[i];
		const bool second = split && wire.from == focus;
		const size_t column = compact ? i/rows : size_t(second);
		const size_t row = compact ? i%rows : second ? i-inputs : i;
		const float x = origin.x + column_width*column;
		const float y = origin.y + (compact ? 13.f : 35.f) + row*21.f;
		drawPort(panel,{x+17,y},wire.color,9,fonts.emphasis,i+1);
		const auto name = portName(*wire.link,graph);
		panel.PushClipRect({x+30,y-10},{x+column_width-5,y+10},true);
		const float text_width = fonts.label->CalcTextSizeA(17,FLT_MAX,0,name.c_str()).x;
		const float pixels = std::clamp(17.f*(column_width-38)/std::max(1.f,text_width),14.f,17.f);
		panel.AddText(fonts.label,pixels,{x+32,y-pixels*.5f},IM_COL32(236,244,252,255),name.c_str());
		panel.PopClipRect();
	}
	if (popup)
	{
		ImGui::Dummy({column_width*columns,height});
		ImGui::EndTooltip();
	}
}


std::vector<ImVec2> routeArrow(const Card& a, const Card& b, float zoom, float port, float target)
{
	const float w = kWidth * zoom;
	const float h = kHeight * zoom;
	const bool vertical = a.stage == b.stage;
	const float dir = a.pos.x <= b.pos.x ? 1.f : -1.f;
	std::vector<ImVec2> points;
	if (vertical)
	{
		points.push_back({ a.pos.x + w / 2, a.pos.y + h });
		if (b.row > a.row + 1)
		{
			const float lane = a.pos.x + w + 17 * zoom;
			points.push_back({ lane, a.pos.y + h });
			points.push_back({ lane, b.pos.y - 13 * zoom });
			points.push_back({ b.pos.x + w / 2, b.pos.y - 13 * zoom });
		}
		points.push_back({ b.pos.x + w / 2, b.pos.y });
	}
	else
	{
		const float x = a.pos.x + (dir > 0 ? w : 0);
		const float u = b.pos.x + (dir > 0 ? 0 : w);
		const float y = a.pos.y + h * (.5f + port);
		const float v = b.pos.y + h * (.5f + target);
		points.push_back({ x, y });
		if (std::abs(u - x) > kStepX * zoom)
		{
			const float lane = std::min(a.pos.y - kStepY * a.row * zoom, b.pos.y - kStepY * b.row * zoom) - (15 + port*22) * zoom;
			points.push_back({ x + dir * (22 + port*28) * zoom, y });
			points.push_back({ x + dir * (22 + port*28) * zoom, lane });
			points.push_back({ u - dir * (22 + target*28) * zoom, lane });
		}
		else points.push_back({ u - dir * (22 + target*28) * zoom, y });
		points.push_back({ u - dir * (22 + target*28) * zoom, v });
		points.push_back({ u, v });
	}
	points.erase(std::unique(points.begin(), points.end(), [](ImVec2 a, ImVec2 b)
	{
		return a.x == b.x && a.y == b.y;
	}), points.end());
	return points;
}


void drawArrow(ImDrawList& draw, const Wire& wire, float zoom, bool animate)
{
	const auto& points = wire.points;
	const auto color = wire.color;
	const bool sync = wire.link->sync;
	const bool vertical = points.back().x == points[points.size()-2].x;
	const float dir = points.front().x <= points.back().x ? 1.f : -1.f;
	const float thickness = std::max(1.35f, 1.95f * zoom) + (animate ? .6f : 0.f);
	float travel = 0;
	float length_total = 0;
	if (animate)
		for (size_t i = 1; i < points.size(); ++i)
			length_total += std::hypot(points[i].x-points[i-1].x, points[i].y-points[i-1].y);
	const float pulse = std::fmod(float(ImGui::GetTime()*74), length_total+35.f);
	for (size_t i = 1; i < points.size(); ++i)
	{
		const auto p = points[i - 1], q = points[i];
		const float length = std::hypot(q.x - p.x, q.y - p.y);
		if (animate && length > 0)
		{
			if (pulse >= travel && pulse < travel+length)
				draw.AddCircleFilled(ImLerp(p,q,(pulse-travel)/length), thickness+1.f, IM_COL32(225,245,255,245));
			travel += length;
		}
		if (!sync)
		{
			if (length < .01f) continue;
			const auto inset = [](ImVec2 pivot, ImVec2 end)
			{
				const float distance = std::hypot(end.x-pivot.x, end.y-pivot.y);
				return distance > 0 ? ImLerp(pivot, end, std::min(.5f, 7.f / distance)) : pivot;
			};
			const ImVec2 begin = i == 1 ? p : inset(p, q);
			const ImVec2 stop = i+1 == points.size() ? q : inset(q, p);
			draw.AddLine(begin, stop, color, thickness);
			if (i+1 < points.size()) draw.AddBezierQuadratic(stop, q, inset(q, points[i+1]), color, thickness, 5);
		}
		else for (float d = 0; d < length; d += 7)
			draw.AddLine(ImLerp(p, q, d / length), ImLerp(p, q, std::min(d + 4, length) / length), color, thickness);
	}
	auto tip = points.back();
	const float inset = std::clamp(5.f*zoom, 3.f, 7.f);
	if (vertical) tip.y -= inset;
	else tip.x -= dir*inset;
	const float r = std::max(3.5f, 5.5f * zoom);

	if (vertical) draw.AddTriangleFilled(tip, { tip.x - r, tip.y - 2*r }, { tip.x + r, tip.y - 2*r }, color);
	else draw.AddTriangleFilled(tip, { tip.x - dir*2*r, tip.y - r }, { tip.x - dir*2*r, tip.y + r }, color);
}


void canvas(Map& map, const Graph& graph, PassMapNavigation& nav, const GraphFonts& fonts)
{
	const ImVec2 start = ImGui::GetCursorScreenPos();
	const ImVec2 size = ImGui::GetContentRegionAvail();
	const ImGuiIO& io = ImGui::GetIO();
	const bool hovered = ImGui::IsWindowHovered();
	float width = 0, height = 0;
	for (auto& col : map.columns)
	{
		if (!col.rows) continue;
		col.left = width;
		width += kStepX;
		height = std::max(height, kFirstRow + kStepY * col.rows);
	}
	if (width <= 0) return;
	if (nav.fit_pending)
	{
		nav.zoom = std::clamp(std::min(size.x / width, size.y / height) / io.FontGlobalScale, kPassMapMinimumZoom, 1.f);
		nav.offset_x = (size.x - width * nav.zoom * io.FontGlobalScale) / 2;
		nav.offset_y = (size.y - height * nav.zoom * io.FontGlobalScale) / 2;
		nav.fit_pending = false;
		ImGui::MarkIniSettingsDirty();
	}
	if (hovered && io.MouseWheel != 0.f)
	{
		const float next = std::clamp(nav.zoom * std::pow(1.15f, io.MouseWheel), kPassMapMinimumZoom, kPassMapMaximumZoom);
		nav.offset_x += (io.MousePos.x - start.x - nav.offset_x) * (1 - next / nav.zoom);
		nav.offset_y += (io.MousePos.y - start.y - nav.offset_y) * (1 - next / nav.zoom);
		nav.zoom = next;
		ImGui::MarkIniSettingsDirty();
	}
	if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
	{
		nav.offset_x += io.MouseDelta.x;
		nav.offset_y += io.MouseDelta.y;
		ImGui::MarkIniSettingsDirty();
	}
	const float z = nav.zoom * io.FontGlobalScale;
	auto& draw = *ImGui::GetWindowDrawList();
	const ImVec2 origin(start.x + nav.offset_x, start.y + nav.offset_y);
	const float step = std::max(10.f, 16*z);
	for (float x = std::fmod(nav.offset_x, step); x < size.x; x += step)
		for (float y = std::fmod(nav.offset_y, step); y < size.y; y += step)
			draw.AddCircleFilled({ start.x+x, start.y+y }, 1.f, IM_COL32(52,65,78,206), 6);

	const auto fontAt = [&nav](ImFont* font) { return render::ImGuiBackend::getFontForScale(font, nav.zoom); };
	auto* title = fontAt(fonts.title);
	auto* label = fontAt(fonts.label);
	auto* number = fontAt(fonts.number);
	auto* emphasis = fontAt(fonts.emphasis);
	const auto text = [&](ImVec2 at, ImFont* font, float size_px, ImU32 color, const std::string& value, float align = 0.f)
	{
		const float pixels = size_px * z;
		if (align) at.x -= font->CalcTextSizeA(pixels, FLT_MAX, 0, value.c_str()).x * align;
		draw.AddText(font, pixels, { std::round(at.x), std::round(at.y) }, color, value.c_str());
	};
	constexpr ImU32 white = IM_COL32(237,243,250,255);
	constexpr ImU32 muted = IM_COL32(173,189,206,255);
	constexpr ImU32 line = IM_COL32(52,65,78,255);
	for (size_t i = 0; i < Count; ++i)
	{
		const auto& col = map.columns[i];
		if (!col.rows) continue;
		const float x = origin.x + (col.left + 23) * z;
		draw.AddRectFilled({ x - 7*z, origin.y + 6*z }, { x + (kWidth + 7)*z, origin.y + (height-12)*z },
			IM_COL32(26,34,43,110), 6*z);
		const float center = x + kWidth*z/2;
		text({ center, origin.y + 7*z }, title, 21, white, kStages[i], .5f);
		const double ratio = map.frames ? col.gpu / map.duration : -1;
		const auto total = map.frames ? std::format("{:.1f} ms · {:.0f}%", col.gpu / map.frames, ratio*100) : "--";
		text({ center, origin.y + 31*z }, emphasis, 17, ImGui::GetColorU32(heat(ratio)), total, .5f);
		draw.AddLine({ x, origin.y + 52*z }, { x+kWidth*z, origin.y + 52*z }, line, 2*z);
	}

	size_t hover = SIZE_MAX, focus = SIZE_MAX;
	for (size_t i = 0; i < map.cards.size(); ++i)
	{
		auto& c = map.cards[i];
		c.pos = { origin.x + (map.columns[c.stage].left + 23)*z, origin.y + (kFirstRow + kStepY*c.row)*z };
		const ImVec2 end(c.pos.x + kWidth*z, c.pos.y + kHeight*z);
		if (hovered && ImGui::IsMouseHoveringRect(c.pos, end))
		{
			hover = i;
			if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
			{
				if (!c.group_key.empty() && ImGui::IsMouseHoveringRect({ c.pos.x + 6*z, c.pos.y + 6*z },
					{ c.pos.x + 31*z, c.pos.y + 33*z }))
				{
					ImGui::MarkIniSettingsDirty();
					if (c.children.empty()) nav.expanded.erase(c.group_key);
					else nav.expanded.insert(c.group_key);
				}
				else
				{
					nav.inspected = c.key;
					ImGui::MarkIniSettingsDirty();
				}
			}
			if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
			{
				nav.focus = nav.focus == c.key ? "" : c.key;
				ImGui::MarkIniSettingsDirty();
			}
		}
		if (nav.focus == c.key) focus = i;
	}
	if (focus == SIZE_MAX) nav.focus.clear();
	const bool isolate = focus != SIZE_MAX && hover != SIZE_MAX && hover != focus &&
		(map.links.contains({ focus, hover }) || map.links.contains({ hover, focus }));
	if (!isolate && hover != SIZE_MAX) focus = hover;
	// Preserve the highlighted route while the pointer moves from a card onto its wire.
	if (focus == SIZE_MAX && hovered && !nav.hover_source.empty())
	{
		for (size_t i = 0; i < map.cards.size(); ++i)
			if (map.cards[i].key == nav.hover_source) focus = i;
	}
	std::set<size_t> inputs, outputs, connected;
	std::vector<Wire> wires;
	std::vector<int> incoming(map.cards.size()), outgoing(map.cards.size());
	for (const auto& [pair, link] : map.links)
	{
		const auto [a,b] = pair;
		if (nav.sync_only && !link.sync) continue;
		const bool active = a == focus || b == focus;
		if (focus != SIZE_MAX && !active) continue;
		if (isolate && a != hover && b != hover) continue;
		const auto& from = map.cards[a];
		const auto& to = map.cards[b];
		if (!active && !nav.all_links && !link.sync)
		{
			if (from.stage == to.stage && to.row != from.row + 1) continue;
			if (connected.contains(b)) continue;
			if (std::abs(from.pos.x - to.pos.x) > (kStepX+1)*z &&
				!(from.owner == Pass::kGBuffer && (to.stage == Occlusion || to.stage == Lighting))) continue;
		}
		connected.insert(b);
		if (from.stage != to.stage)
		{
			++outgoing[a];
			++incoming[b];
		}
		const auto color = link.sync ? IM_COL32(255,204,122,255) : !active ? IM_COL32(140,177,208,180) :
			b == focus ? IM_COL32(112,189,255,255) : IM_COL32(101,219,172,255);
		wires.push_back({ a, b, &link, {}, color });
	}
	std::vector<int> in_slot(map.cards.size()), out_slot(map.cards.size());
	const auto port = [](int index, int total)
	{
		return total < 2 ? 0.f : .78f * (float(index)/(total-1) - .5f);
	};
	const Wire* hit = nullptr;
	float closest = 6.f;
	for (auto& wire : wires)
	{
		const auto a = wire.from, b = wire.to;
		const auto& from = map.cards[a];
		const auto& to = map.cards[b];
		const bool vertical = from.stage == to.stage;
		wire.points = routeArrow(from, to, z, vertical ? 0.f : port(out_slot[a]++, outgoing[a]),
			vertical ? 0.f : port(in_slot[b]++, incoming[b]));
		if (hovered && hover == SIZE_MAX)
		{
			const float distance = wireDistance(wire, io.MousePos);
			if (distance < closest)
			{
				closest = distance;
				hit = &wire;
			}
		}
	}
	nav.hover_source = (hit || hover != SIZE_MAX) && focus != SIZE_MAX ? map.cards[focus].key : "";
	if (hovered && hover == SIZE_MAX && !hit && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) nav.focus.clear();
	for (auto& wire : wires)
	{
		const bool shared = hit && hit != &wire && wire.from == hit->from &&
			std::ranges::any_of(wire.link->bindings, [&](const auto& binding)
			{
				return std::ranges::any_of(hit->link->bindings, [&](const auto& other)
				{
					return binding.writer == other.writer;
				});
			});
		if (hit && hit != &wire && !shared)
			wire.color = (wire.color & ~IM_COL32_A_MASK) | IM_COL32(0,0,0,52);
		else
		{
			if (wire.from == focus || hit) outputs.insert(wire.to);
			if (wire.to == focus || hit) inputs.insert(wire.from);
		}
		if (&wire != hit) drawArrow(draw, wire, z, !hit && focus != SIZE_MAX);
	}
	if (hit)
	{
		drawArrow(draw, *hit, z, true);
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			nav.link_from = map.cards[hit->from].key;
			nav.link_to = map.cards[hit->to].key;
			ImGui::OpenPopup("Link resources");
		}
		if (!ImGui::IsPopupOpen("Link resources"))
		{
			ImGui::BeginTooltip();
			wireDetails(*hit, map, graph, true);
			ImGui::EndTooltip();
		}
	}

	for (size_t i = 0; i < map.cards.size(); ++i)
	{
		const auto& card = map.cards[i];
		const auto& node = graph.nodes[card.node];
		const double share = map.frames ? card.gpu / map.duration : -1;
		const auto tone = heat(share);
		const auto color = ImGui::GetColorU32(tone);
		const auto at = [&](float x, float y) { return ImVec2(card.pos.x + x*z, card.pos.y + y*z); };
		const auto end = at(kWidth, kHeight);
		const auto border = ImGui::GetColorU32(ImLerp(ImGui::ColorConvertU32ToFloat4(line), tone, .55f));
		const auto fill = ImGui::GetColorU32(ImLerp(ImVec4(.063f,.082f,.106f,1), tone, .10f));
		draw.AddRectFilled(card.pos, end, fill, 4*z);
		draw.AddRect(card.pos, end, focus == i ? color : border, 4*z, 0, focus == i ? 2.f : 1.f);
		draw.AddRectFilled(card.pos, at(3, kHeight), color, 3*z, ImDrawFlags_RoundCornersLeft);
		draw.PushClipRect(at(5, 1), at(kWidth-5, kHeight-1), true);
		auto name = !card.children.empty() ? groupName(card, node.name) : node.name == "Postprocess" ? std::string("Tone mapping") : node.name;
		if (auto slash = name.rfind('/'); slash != std::string::npos) name.erase(0, slash+1);
		if (card.group_key.empty()) text(at(11, 11), number, 15, muted, std::format("{:02}", i+1));
		else
		{
			const auto accent = IM_COL32(145,206,255,255);
			draw.AddRectFilled(at(8, 9), at(29, 30), IM_COL32(52,81,110,255), 4*z);
			draw.AddLine(at(13, 19), at(24, 19), accent, 2*z);
			if (!card.children.empty()) draw.AddLine(at(18, 14), at(18, 25), accent, 2*z);
		}
		const float available = (kWidth-45) * z;
		if (title->CalcTextSizeA(18*z, FLT_MAX, 0, name.c_str()).x > available)
		{
			auto split = name.find_last_of(' ');
			while (split != std::string::npos && title->CalcTextSizeA(18*z, FLT_MAX, 0, name.c_str(), name.c_str()+split).x > available)
				split = split ? name.find_last_of(' ', split-1) : std::string::npos;
			if (split != std::string::npos)
			{
				text(at(32, 9), title, 18, white, name.substr(0, split));
				name.erase(0, split+1);
				text(at(11, 27), title, 18, white, name);
			}
			else text(at(32, 9), title, 18, white, name);
		}
		else text(at(32, 9), title, 18, white, name);
		text(at(11, 52), emphasis, 17, color, map.frames ? std::format("GPU {:.2f}", card.gpu/map.frames) : "GPU --");
		const double cpu = map.frames ? card.cpu / map.frames : card.cpu;
		text(at(kWidth-10, 52), number, 15, muted, cpu > 0 ? std::format("CPU {:.2f}", cpu) : "CPU --", 1.f);
		text(at(11, 71), label, 16, node.queue == render::ECommandListType::kCompute ? IM_COL32(196,162,255,255) : white,
			card.mixed_queue ? "Mixed" : kGraphQueues[static_cast<size_t>(node.queue)]);
		text(at(kWidth-10, 71), label, 16, white, card.thread, 1.f);
		draw.AddRectFilled(at(11, 97), at(kWidth-10, 101), line, 2*z);
		if (share > 0) draw.AddRectFilled(at(11, 97), at(11 + std::max(1.f, float(share)*(kWidth-21)), 101), color, 2*z);
		draw.PopClipRect();
		if (inputs.contains(i) || outputs.contains(i))
			draw.AddRect(card.pos, end, inputs.contains(i) ? IM_COL32(112,189,255,255) : IM_COL32(101,219,172,255), 4*z, 0, 2.f);
		else if (focus != SIZE_MAX && focus != i)
			draw.AddRectFilled(card.pos, end, IM_COL32(17,24,31,161), 5*z);
	}
	drawPorts(draw, wires, map, graph, fonts, focus, hover != SIZE_MAX, z, hit);
	ImGui::SetNextWindowSizeConstraints({ 0,0 }, { size.x, std::max(120.f,size.y*.8f) });
	if (ImGui::BeginPopup("Link resources"))
	{
		bool found = false;
		for (const auto& [pair, link] : map.links)
		{
			const auto [a,b] = pair;
			if (map.cards[a].key != nav.link_from || map.cards[b].key != nav.link_to) continue;
			wireDetails({ a,b,&link,{},white }, map, graph, false);
			found = true;
			break;
		}
		if (!found) ImGui::TextDisabled("Link unavailable in this frame.");
		ImGui::EndPopup();
	}
}

Map prepareMap(render::IRenderer& renderer, PassMapFrameState& frame, const PassMapNavigation& nav)
{
	const auto& live = renderer.getPassMapFrameGraph();
	const auto& graph = frame.frozen ? frame.frozen->graph : live;
	const auto& status = frame.frozen ? frame.frozen->statuses : renderer.getPassFrameStatus();
	const auto passes = buildMap(graph, status);
	auto map = groupPasses(passes, graph.recording, nav);
#ifdef BOREAL_PROFILING
	if (frame.frozen) accumulate(map, graph.recording, graph);
	else
	{
		for (auto it = frame.history.rbegin(); it != frame.history.rend() && map.frames < 16; ++it)
			accumulate(map, graph.recording, (*it)->graph);
		if (frame.history.empty() || frame.history.back()->graph.frame_id != live.frame_id) accumulate(map, graph.recording, live);
	}
#endif
	return map;
}


void drawCanvasWindow(render::IRenderer& renderer, bool& open, bool& pinned, PassMapFrameState& frame,
	PassMapNavigation& nav, const GraphFonts& fonts, Map& map)
{
	// Include the menu bar even on its first visible frame.
	const auto work = static_cast<ImGuiViewportP*>(ImGui::GetMainViewport())->GetBuildWorkRect();
	const auto viewport = work.GetSize();
	ImGui::SetNextWindowPos(work.GetCenter(), ImGuiCond_FirstUseEver, { .5f, .5f });
	ImGui::SetNextWindowSize({ viewport.x * .96f, viewport.y * .94f }, ImGuiCond_FirstUseEver);
	const float scale = ImGui::GetIO().FontGlobalScale;
	ImGui::SetNextWindowSizeConstraints({ std::min(520.f, viewport.x), std::min(280.f * scale, viewport.y) }, viewport);
	if (!beginPinnableWindow(kRenderGraphWindowName, open, pinned))
	{
		ImGui::End();
		return;
	}
	const auto& live = renderer.getPassMapFrameGraph();
	ImGui::AlignTextToFramePadding();
	const auto top = ImGui::GetCursorPos();
	const float available = ImGui::GetContentRegionAvail().x;
	const auto& style = ImGui::GetStyle();
	const float gap = style.ItemSpacing.x;
	const auto width = [&](const char* label) { return ImGui::CalcTextSize(label).x + 2.f * style.FramePadding.x; };
	const float links = width("All links") + ImGui::GetFrameHeight();
	const float freeze = std::max(width("Freeze Frame"), width("Resume Live"));
	const float controls = width("100%") + width("Fit to View") + links + freeze + 3.f * gap;
	// Reserve room for the frame counters before laying out the buttons.
	float metrics_width;
	float cpu_width;
	float row_height;
	{
		render::ImGuiFontScope scaled(1.25f, fonts.title);
		cpu_width = ImGui::CalcTextSize("Frame  #00000000CPU  000.00 ms").x + 24.f;
		metrics_width = cpu_width + ImGui::CalcTextSize("GPU  000.00 ms").x + 24.f;
		row_height = ImGui::GetFrameHeightWithSpacing();
	}
	const bool separate = available < controls + gap + metrics_width;
	if (separate)
	{
		const int rows = available >= metrics_width ? 1 : available >= cpu_width ? 2 : 3;
		ImGui::SetCursorPosY(top.y + rows * row_height + 4);
	}
	const auto same_line_if_fits = [&](float item_width)
	{
		if (ImGui::GetItemRectMax().x + gap + item_width <= ImGui::GetWindowPos().x + top.x + available)
			ImGui::SameLine();
	};
	ImGui::SetCursorPosX(top.x + std::max(0.f, available - controls));
	if (ImGui::Button(std::format("{:.0f}%###GraphZoom", nav.zoom*100).c_str()))
	{
		nav.zoom = 1.f;
		nav.offset_x = nav.offset_y = 0.f;
		ImGui::MarkIniSettingsDirty();
	}
	ImGui::SetItemTooltip("Reset zoom and pan to 100%%");
	same_line_if_fits(width("Fit to View"));
	if (ImGui::Button("Fit to View")) nav.fit_pending = true;
	ImGui::SetItemTooltip("Wheel to zoom, middle drag to pan");
	same_line_if_fits(links);
	int mode = nav.sync_only ? 2 : nav.all_links ? 1 : 0;
	ImGui::SetNextItemWidth(links);
	if (ImGui::Combo("##Links", &mode, "Focus\0All links\0Sync\0"))
	{
		nav.sync_only = mode == 2;
		nav.all_links = mode == 1;
		nav.focus.clear();
		nav.hover_source.clear();
		ImGui::MarkIniSettingsDirty();
	}
	same_line_if_fits(freeze);
	if (ImGui::Button(frame.frozen ? "Resume Live###Freeze" : "Freeze Frame###Freeze"))
	{
		if (frame.frozen) frame.frozen.reset();
		else if (!frame.history.empty() && frame.history.back()->graph.frame_id == live.frame_id) frame.frozen = frame.history.back();
		else frame.frozen = std::make_shared<const PassMapFrameSnapshot>(renderer.getPassFrameStatus(), live, nullptr);
	}
	const float below = ImGui::GetCursorPosY();
	const auto& graph = frame.frozen ? frame.frozen->graph : live;
	map = prepareMap(renderer, frame, nav);
	const auto number = map.frames ? map.latest : graph.frame_id;
	const auto sample = std::ranges::find_if(frame.history, [&](const auto& item) { return item->graph.frame_id == number; });
	const auto* snapshot = frame.frozen ? &*frame.frozen : sample == frame.history.end() ? nullptr : sample->get();
	ImGui::SetCursorPos(top);
	{
		render::ImGuiFontScope scaled(1.25f, fonts.title);
		ImGui::AlignTextToFramePadding();
		ImGui::Text("Frame  #%llu", static_cast<unsigned long long>(number));
		ImGui::SetItemTooltip("Latest complete GPU frame when available. Live cards average up to 16 frames.");
		if (available >= cpu_width) ImGui::SameLine(0, 24);
		const auto cpu = snapshot ? snapshot->cpu : nullptr;
		const auto time = cpu && cpu->number == number ?
			std::format("{:.2f} ms", std::chrono::duration<double, std::milli>(cpu->end-cpu->begin).count()) : "--";
		ImGui::TextColored({ .44f,.85f,.72f,1.f }, "CPU  %s", time.c_str());
		ImGui::SetItemTooltip("Total CPU frame duration, including waits. Parallel threads are not summed.");
		if (available >= metrics_width) ImGui::SameLine(0, 24);
		const auto gpu = map.frames ? std::format("{:.2f} ms", map.latest_gpu) : "--";
		ImGui::TextColored({ .52f,.78f,1.f,1.f }, "GPU  %s", gpu.c_str());
		ImGui::SetItemTooltip("First to last GPU timestamp in this frame, including gaps across queues.");
	}
	ImGui::SetCursorPosY(std::max(below, ImGui::GetCursorPosY()));
	ImGui::Separator();
	ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(16,21,27,255));
	const float canvas_height = std::max(80.f, ImGui::GetContentRegionAvail().y - 2.f * ImGui::GetTextLineHeightWithSpacing() - 12.f);
	if (ImGui::BeginChild("Frame canvas", { 0, canvas_height }, ImGuiChildFlags_None,
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove))
	{
		if (map.cards.empty()) ImGui::TextDisabled("Waiting for graph recording");
		else canvas(map, graph.recording, nav, fonts);
	}
	ImGui::EndChild();
	ImGui::PopStyleColor();
	std::array<size_t, 3> queues{};
	for (const auto& node : graph.recording.nodes) if (!node.group) ++queues[static_cast<size_t>(node.queue)];
	ImGui::PushFont(render::ImGuiBackend::getFontForScale(fonts.number));
	if (available < 325.f * scale)
		ImGui::TextDisabled("D %zu   C %zu   Copy %zu", queues[0], queues[1], queues[2]);
	else if (available < 500.f * scale)
		ImGui::TextDisabled("Direct %zu  Compute %zu  Copy %zu", queues[0], queues[1], queues[2]);
	else ImGui::TextDisabled("%zu passes  ·  Direct %zu  ·  Compute %zu  ·  Copy %zu",
		queues[0] + queues[1] + queues[2], queues[0], queues[1], queues[2]);
	ImGui::PopFont();
	ImGui::Separator();
	ImGui::PushFont(render::ImGuiBackend::getFontForScale(fonts.emphasis));
	const bool compact = available < 345.f * scale;
	ImGui::TextColored(ImVec4(.47f,.74f,1.f,1.f), compact ? "Inputs" : "--> Inputs");
	ImGui::SameLine();
	ImGui::TextColored(ImVec4(.42f,.84f,.70f,1.f), compact ? "Outputs" : "Outputs -->");
	ImGui::SameLine();
	ImGui::TextColored({ 1.f,.8f,.48f,1.f }, compact ? "Sync" : "- - Sync");
	ImGui::PopFont();
	if (available > 980.f * scale)
	{
		ImGui::SameLine();
		ImGui::TextUnformatted("RMB: pin   Click link: resources");
	}
	if (available < 635.f * scale)
	{
		ImGui::End();
		return;
	}
	ImGui::SameLine(top.x + available - 320.f * scale);
	ImGui::TextDisabled("GPU frame share");
	for (const int percent : { 15, 35, 55 })
	{
		ImGui::SameLine();
		const auto marker = ImGui::GetCursorScreenPos();
		ImGui::GetWindowDrawList()->AddRectFilled({ marker.x, marker.y+4 }, { marker.x+9, marker.y+13 }, ImGui::GetColorU32(heat(percent / 100.)), 2.f);
		ImGui::Dummy({ 9, 14 });
		ImGui::SameLine(0, 4);
		ImGui::TextDisabled("%s", percent == 15 ? "< 15%" : percent == 55 ? ">= 55%" : "35%");
	}
	ImGui::End();
}

}  // namespace


void drawPassMap(render::IRenderer& renderer, scene::Scene& scene, RenderQualityPreferences& preferences,
	DebugWindowState& graph_window, std::span<DebugWindowState> windows, bool menu_visible, bool detailed_timings,
	PassMapFrameState& frame, PassMapNavigation& nav, const GraphFonts& fonts)
{
	Map map;
	if (graph_window.isVisible(menu_visible))
	{
		drawCanvasWindow(renderer, graph_window.open, graph_window.pinned, frame, nav, fonts, map);
		graph_window.pinned &= graph_window.open;
		if (!graph_window.open) graph_window.plot.reset();
	}
	if (map.cards.empty())
	{
		if (std::ranges::none_of(windows, [&](const auto& window) { return window.isVisible(menu_visible); })) return;
		map = prepareMap(renderer, frame, nav);
	}
	const auto& graph = frame.frozen ? frame.frozen->graph : renderer.getPassMapFrameGraph();
	Inspection view{ scene, renderer, preferences, frame, graph.recording, map, detailed_timings };
	const auto requested = std::exchange(nav.inspected, {});
	const auto clicked = std::ranges::find(map.cards, requested, &Card::key);
	DebugWindowState* focus = nullptr;
	if (clicked != map.cards.end())
	{
		if (const auto* pass = findPassMapPass(clicked->owner))
		{
			auto& window = windows[pass - kPasses];
			window.open = true;
			if (!menu_visible) window.pinned = true;
			if (window.selected_node != clicked->key) window.child = 0;
			window.selected_node = clicked->key;
			focus = &window;
			ImGui::MarkIniSettingsDirty();
		}
		else graph_window.selected_node = clicked->key;
	}
	for (size_t index = 0; index < windows.size(); ++index)
	{
		auto& window = windows[index];
		if (!window.isVisible(menu_visible) && focus != &window) continue;
		const auto& pass = kPasses[index];
		const Card* selected = nullptr;
		for (const auto& card : map.cards)
		{
			if (card.owner != pass.pass) continue;
			if (!selected) selected = &card;
			if (card.key == window.selected_node)
			{
				selected = &card;
				break;
			}
		}
		inspect(view, window, &pass, selected, focus == &window);
		window.pinned &= window.open;
		if (!window.open) window.plot.reset();
	}
	if (graph_window.isVisible(menu_visible) && !graph_window.selected_node.empty())
	{
		const auto it = std::ranges::find(map.cards, graph_window.selected_node, &Card::key);
		if (it != map.cards.end() && !findPassMapPass(it->owner))
		{
			inspect(view, graph_window, nullptr, &*it, requested == graph_window.selected_node);
		}
		else graph_window.selected_node.clear();
	}
	if (graph_window.selected_node.empty()) graph_window.plot.reset();
	// Keep the recording alive until all inspectors have finished reading it.
	if (view.resume) frame.frozen.reset();
	else if (view.freeze) frame.frozen = view.freeze;
}

}  // namespace engine
