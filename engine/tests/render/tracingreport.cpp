#include "tracingroute.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>


namespace {

using namespace render::test::tracing;

constexpr double kBudget = 1000.0 / kFramesPerSecond;
constexpr size_t kFrameCount = std::size(kViews) * kTicksPerView;

// These are the ten outer query zones of the two-bounce route. Software compaction and traversal are children.
constexpr std::string_view kQueries[] = {
	"Diffuse closest hits/Trace unified diffuse closest hits/RT Sky primary",
	"Diffuse visibility/Sun Shadow Rays/Trace shadow hits/RT GI sun",
	"Diffuse bounce/Diffuse path bounces/Trace closest hits/RT GI bounce",
	"Diffuse bounce/Diffuse path bounces/Trace terminal sky visibility/RT GI bounce",
	"Diffuse bounce/Diffuse path bounces/Sun Shadow Rays/Trace shadow hits/RT GI sun",
	"Indirect Specular/Trace closest hits/RT Specular primary",
	"Specular visibility/Sun Shadow Rays/Trace shadow hits/RT Specular sun",
	"Specular bounce/Diffuse path bounces/Trace closest hits/RT Specular bounce",
	"Specular bounce/Diffuse path bounces/Trace terminal sky visibility/RT Specular bounce",
	"Specular bounce/Diffuse path bounces/Sun Shadow Rays/Trace shadow hits/RT Specular sun"
};

struct Sample
{
	const char* view;
	bool motion;
	double graph;
	double trace;
	double generation;
	double shading;
};

struct Frame
{
	uint64_t id = 0;
	double begin = std::numeric_limits<double>::max();
	double end = 0;
	double busy = 0;
	std::vector<std::string> lists;
	std::map<std::string, double, std::less<>> zones;

	double zone(std::string_view name) const
	{
		const auto it = zones.find(name);
		if (it == zones.end()) throw std::runtime_error(std::format("Missing zone '{}'", name));
		return it->second;
	}
};


template<typename T>
T number(std::string_view field)
{
	T value{};
	const auto end = field.data() + field.size();
	const auto parsed = std::from_chars(field.data(), end, value);
	if (parsed.ec != std::errc{} || parsed.ptr != end) throw std::runtime_error(std::format("Invalid number '{}'", field));
	return value;
}


std::string_view column(std::string_view& row)
{
	const auto tab = row.find('\t');
	if (tab == row.npos) throw std::runtime_error("Missing TSV field");
	const auto result = row.substr(0, tab);
	row.remove_prefix(tab + 1);
	return result;
}


void addTiming(Frame& frame, std::string_view row)
{
	const auto type = column(row);
	auto name = column(row);
	const double ms = number<double>(column(row));
	const double start = number<double>(row);
	if (name.empty() || ms < 0 || !std::isfinite(ms) || !std::isfinite(start) || !std::isfinite(start + ms))
		throw std::runtime_error("Invalid timestamp or empty name");
	if (type == "list")
	{
		if (!frame.zones.empty()) throw std::runtime_error("List after profiling zones");
		frame.begin = std::min(frame.begin, start);
		frame.end = std::max(frame.end, start + ms);
		frame.busy += ms;
		frame.lists.emplace_back(name);
		return;
	}

	if (type != "zone" || start != 0) throw std::runtime_error("Invalid row type or nonzero zone start");
	constexpr std::string_view prefix = "Deferred renderer/";
	if (name.starts_with(prefix)) name.remove_prefix(prefix.size());
	if (!frame.zones.emplace(name, ms).second) throw std::runtime_error(std::format("Duplicate zone '{}'", name));
}


Sample measure(const Frame& frame, const char* view, bool motion, bool dxr)
{
	const double span = frame.end - frame.begin;
	// Allow for rounding of calibrated Direct timestamps.
	if (span <= 0 || !std::isfinite(span) || frame.busy > span + 0.05) throw std::runtime_error("Invalid Direct list span");

	size_t queries = 0;
	for (const auto& [path, ms] : frame.zones)
	{
		const auto leaf = std::string_view(path).substr(path.rfind('/') + 1);
		if (leaf.starts_with("RT ")) ++queries;
	}
	if (queries != std::size(kQueries)) throw std::runtime_error("Unexpected query count");

	double trace = 0;
	for (const auto path : kQueries)
	{
		trace += frame.zone(path);
		const bool software = frame.zones.contains(std::string(path) + "/BVH traversal");
		if (software == dxr) throw std::runtime_error(std::format("Backend mismatch at '{}'", path));
		if (software && (path.find("shadow hits") != path.npos || path.find("terminal sky") != path.npos))
			frame.zone(std::string(path) + "/Compact active ray indices");
	}

	const double generation = frame.zone("Diffuse bounce/Diffuse path bounces/Generate bounce rays") +
		frame.zone("Diffuse bounce/Diffuse path bounces/Shade and generate bounce rays") +
		frame.zone("Specular bounce/Diffuse path bounces/Generate bounce rays") +
		frame.zone("Specular bounce/Diffuse path bounces/Shade and generate bounce rays");
	const double shading = frame.zone("Diffuse shading/Shade hits") + frame.zone("Specular shading/Shade hits");
	if (trace <= 0 || generation <= 0 || shading <= 0 || trace + generation + shading > span + 0.05)
		throw std::runtime_error("Invalid or overlapping tracing stage times");
	return { view, motion, span, trace, generation, shading };
}


struct Dataset
{
	std::string_view backend;
	std::vector<Sample> samples;
	std::vector<const char*> files;
};

struct Route
{
	std::vector<std::string> lists;
	std::set<double> starts;
};


void readRun(const char* path, Dataset& data, Route& route)
{
	std::ifstream input(path);
	std::string line;
	if (!std::getline(input, line) || line != kTimingHeader) throw std::runtime_error(std::format("{}: missing or invalid header", path));

	const bool dxr = data.backend == "dxr";
	size_t index = 0;
	size_t line_number = 1;
	Frame frame;
	auto finish = [&]
	{
		const auto& view = kViews[index / kTicksPerView];
		const auto tick = static_cast<int>(index % kTicksPerView);
		const bool initial = index == 0;
		if (frame.zones.contains("Build DXR BLAS/TLAS") != (initial && dxr) ||
			frame.zones.contains("Build ray tracing scene BVH") != (initial && !dxr))
			throw std::runtime_error("Missing or unexpected acceleration structure build for the requested backend");
		if (initial)
		{
			if (!route.starts.insert(frame.begin).second) throw std::runtime_error("Repeated run with identical start timestamp");
			// Only the first frame uploads static data. Preserve repeated list names and their order.
			std::erase(frame.lists, "Upload mesh instances");
			std::erase(frame.lists, "Upload mesh decals");
		}
		if (route.lists.empty()) route.lists = frame.lists;
		if (frame.lists != route.lists) throw std::runtime_error("Direct command list sequence changed");

		const bool motion = tick >= kWarmup && tick < kWarmup + kMotion;
		const auto sample = measure(frame, view.name, motion, dxr);
		if (motion || tick >= kTicksPerView - kStatic) data.samples.push_back(sample);
		++index;
	};

	try
	{
		while (std::getline(input, line))
		{
			++line_number;
			if (input.eof()) throw std::runtime_error("Truncated final row");
			std::string_view row(line);
			const auto view = column(row);
			const auto tick = number<size_t>(column(row));
			const auto id = number<uint64_t>(column(row));
			if (line_number == 2) frame.id = id;
			if (id != frame.id)
			{
				if (id <= frame.id) throw std::runtime_error("Repeated or reversed frame ID");
				finish();
				frame = {};
				frame.id = id;
			}
			if (index >= kFrameCount || view != kViews[index / kTicksPerView].name || tick != index % kTicksPerView)
				throw std::runtime_error("Missing or out-of-order view, tick or frame");
			addTiming(frame, row);
		}
		if (input.bad() || line_number == 1) throw std::runtime_error("Unreadable or empty file");
		finish();
		if (index != kFrameCount) throw std::runtime_error(std::format("Expected {} frames, found {}", kFrameCount, index));
	}
	catch (const std::exception& error)
	{
		throw std::runtime_error(std::format("{} near row {} (frame {}): {}", path, line_number, frame.id, error.what()));
	}
}


double percentile(const std::vector<double>& sorted, double fraction)
{
	const double at = static_cast<double>(sorted.size() - 1) * fraction;
	const auto lower = static_cast<size_t>(at);
	return std::lerp(sorted[lower], sorted[static_cast<size_t>(std::ceil(at))], at - static_cast<double>(lower));
}


double printRow(const Dataset& data, const char* label, const char* view, const char* window, double baseline)
{
	std::vector<double> graph, trace, generation, shading, reductions;
	size_t over = 0;
	for (const Sample& sample : data.samples)
	{
		if (view && sample.view != view) continue;
		if (window && std::string_view(window) != (sample.motion ? "motion" : "static")) continue;
		graph.push_back(sample.graph);
		trace.push_back(sample.trace);
		generation.push_back(sample.generation);
		shading.push_back(sample.shading);
		over += sample.graph > kBudget;
		// What uniform reduction of generation and primary shading would bring this frame within budget?
		reductions.push_back(std::max(0.0, sample.graph - kBudget) / (sample.generation + sample.shading));
	}
	for (auto* values : { &graph, &trace, &generation, &shading, &reductions }) std::sort(values->begin(), values->end());
	const double median = percentile(graph, 0.5);
	std::printf("%-10s %-7s %s %6zu %7.2f %7.2f %6zu %7.2f %7.2f %7.2f", view ? view : "All", window ? window : "both",
		label, graph.size(), median, percentile(graph, 0.95), over, percentile(trace, 0.5), percentile(generation, 0.5), percentile(shading, 0.5));
	// Use an actual frame rank, since at most floor(5% of the samples) may miss the target.
	const double cut = reductions[reductions.size() - reductions.size() / 20 - 1];
	if (cut > 1) std::printf("  >100%%");
	else std::printf(" %5.1f%%", cut * 100);
	if (baseline > 0) std::printf(" %+7.2f %6.2fx", median - baseline, baseline / median);
	std::puts("");
	return median;
}

}  // namespace


int main(int argc, char** argv)
try
{
	constexpr auto usage = "Usage: tracingreport (software|dxr) run.tsv ... [--vs (software|dxr) run.tsv ...]";
	Route route;
	int arg = 1;
	const auto load = [&]
	{
		if (arg >= argc) throw std::runtime_error(usage);
		Dataset data{ argv[arg++], {}, {} };
		if (data.backend != "dxr" && data.backend != "software") throw std::runtime_error(usage);
		while (arg < argc && std::string_view(argv[arg]) != "--vs")
		{
			if (std::filesystem::path(argv[arg]).extension() == ".partial") throw std::runtime_error("Unpublished benchmark output");
			readRun(argv[arg], data, route);
			data.files.push_back(argv[arg++]);
		}
		if (data.samples.empty()) throw std::runtime_error(usage);
		return data;
	};
	const auto a = load();
	Dataset b;
	if (arg < argc)
	{
		++arg;
		b = load();
		if (arg != argc) throw std::runtime_error(usage);
	}

	const auto printFiles = [](const char* label, const Dataset& data)
	{
		std::printf("%s (%s)", label, data.backend.data());
		for (const auto* path : data.files) std::printf("  %s", path);
		std::puts("");
	};
	printFiles("A", a);
	if (!b.samples.empty()) printFiles("B", b);
	std::printf("Offscreen GPU ms without Present. Over = graph above %.3f ms. Trace, Gen and Shade are medians.\n", kBudget);
	std::puts("Cut95 = estimated reduction in Gen + Shade to fit 95% of frames at constant cost elsewhere.");
	if (!b.samples.empty()) std::puts("Delta = B - A, ratio = A / B (median graph).");
	std::printf("View       Window  ID Frames     p50     p95   Over   Trace     Gen   Shade  Cut95");
	std::puts(b.samples.empty() ? "" : "   Delta   Ratio");
	const auto printView = [&](const char* view)
	{
		for (const char* window : std::array<const char*, 3>{ "motion", "static", nullptr })
		{
			const double baseline = printRow(a, "A", view, window, 0);
			if (!b.samples.empty()) printRow(b, "B", view, window, baseline);
		}
	};
	for (const auto& view : kViews) printView(view.name);
	printView(nullptr);
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
