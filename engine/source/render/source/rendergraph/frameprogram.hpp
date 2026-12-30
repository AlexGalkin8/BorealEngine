#pragma once

#ifdef BOREAL_PROFILING
#include "debug/gpucommandlistprofiler.hpp"
#endif
#include "interface/texture.h"
#include <engine/core/utility/profiler.h>
#include "interface/buffer.h"

#include <engine/render/passmapresources.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>


namespace render {

// Diagnostics for the surviving schedule. Resource bindings observed during
// recording can enrich Pass Map, but cannot change compiled liveness.
class FrameProgram final
{
public:
	using Clock = std::chrono::steady_clock;

	explicit FrameProgram(GraphRecording& graph) : graph_(graph)
	{
		graph.list_timings.reset();
#ifdef BOREAL_PROFILING
		if (core::GpuTimingFrameScope::getCurrent()) graph.list_timings = std::make_shared<GraphRecording::ListTimings>();
#endif
		graph.nodes.clear();
		graph.resources.clear();
		graph.issues.clear();
		graph.stats = {};
		graph.culled = 0;
	}

	GraphRecording::Statistics& stats() { return graph_.stats; }

	void start() { start_ = Clock::now(); }
	double elapsed()
	{
		const auto now = Clock::now();
		return std::chrono::duration<double, std::milli>(now - std::exchange(start_, now)).count();
	}

	void reserve(size_t nodes, size_t resources, size_t values)
	{
		graph_.nodes.reserve(nodes);
		graph_.resources.reserve(resources + values);
		resources_.reserve(resources);
		known_.reserve(resources);
		values_.assign(values, SIZE_MAX);
	}

	template<class Resource>
	void track(Resource& resource, size_t first, size_t last, bool transient)
	{
		auto [it, inserted] = known_.try_emplace(&resource, Interval{ first, last });
		if (!inserted)
		{
			// A physical slot may be idle between two distinct logical lifetimes.
			auto& interval = it->second;
			const size_t index = aliases_.size();
			aliases_.push_back(interval);
			interval = { first, last, index };
		}
		if (!transient) return;
		auto& totals = stats();
		++totals.logical_count;
		totals.logical_bytes += resource.defaultHeapBytes();
		if (inserted)
		{
			++totals.slot_count;
			totals.physical_bytes += resource.defaultHeapBytes();
		}
	}

	size_t begin(const std::string& name, bool group, size_t position, size_t access_count, ECommandListType queue = ECommandListType::kDirect)
	{
		position_ = position;
		const size_t index = graph_.nodes.size();
		graph_.nodes.push_back({ name, {}, group, queue });
		graph_.nodes.back().schedule_position = position;
		graph_.nodes.back().accesses.reserve(access_count);
		return index;
	}

	CommandRecording& addRecording(size_t index) { return graph_.nodes[index].recordings.emplace_back(); }

	void trackList(size_t index, ICommandList& commands, const std::array<size_t, 3>& waits, bool signal)
	{
		graph_.nodes[index].waits = waits;
		graph_.nodes[index].signal = signal;
#ifdef BOREAL_PROFILING
		if (!graph_.list_timings) return;
		const auto& node = graph_.nodes[index];
		auto& sample = graph_.list_timings->emplace_back(index, node.name, node.queue);
		GpuCommandListProfiler::trackGraphList(commands, { graph_.list_timings, &sample });
#endif
	}

	void rasterTiming(size_t lists, Clock::time_point begin)
	{
		auto& node = graph_.nodes.back();
		node.recording_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
		node.command_lists = lists;
	}

	void culled(size_t count) { graph_.culled += count; }

	size_t value(size_t handle, const std::string& name)
	{
		auto& value = values_[handle];
		if (value == SIZE_MAX)
		{
			value = graph_.resources.size();
			const auto position = graph_.nodes.size() - 1;
			graph_.resources.push_back({ name, position, position, 0, 0, 0, false });
		}
		return value;
	}

	// An allocation can have several distinct logical lifetimes. Imports resolve to
	// the current lifetime, while the first use of each new slot starts a new one.
	template<class Resource>
	size_t bind(Resource& resource, const std::string& name, const void* logical, bool external)
	{
		auto [entry, inserted] = resources_.try_emplace(&resource);
		if (inserted || (logical && entry->second.logical != logical))
		{
			entry->second = { logical, graph_.resources.size() };
			auto& info = graph_.resources.emplace_back(GraphRecording::Resource{ name, graph_.nodes.size() - 1, graph_.nodes.size() - 1 });
			info.id = resource.getID();
			if (info.name.empty()) info.name = "Resource #" + std::to_string(info.id);
			info.transient = !external;
			if constexpr (requires { resource.getWidth(); })
			{
				info.width = resource.getWidth();
				info.bytes = resource.defaultHeapBytes();
				info.height = resource.getHeight();
				info.depth = resource.getDesc().depth;
				info.cube = resource.getDesc().cube;
				info.format = resource.getDesc().format;
				info.mips = resource.getDesc().mipCount;
			}
			else
			{
				info.bytes = resource.getDesc().size;
				info.stride = resource.getDesc().stride;
				info.usage = resource.getDesc().usage;
			}
		}
		return entry->second.index;
	}

	void access(size_t node, size_t resource, bool read, bool write, std::optional<EResourceState> state = {})
	{
		graph_.resources[resource].last = node;
		auto& uses = graph_.nodes[node].accesses;
		for (auto& use : uses)
		{
			if (use.resource != resource) continue;
			use.read |= read;
			use.write |= write;
			if (state) use.state = state;
			return;
		}
		uses.push_back({ resource, read, write, state });
	}

	// Check the original declaration before enriching diagnostics with private
	// history, material and SDK resources outside the transient allocator.
	template<class Resource>
	void binding(size_t node, Resource& resource, bool writable, std::optional<EResourceState> state = {})
	{
		const auto entry = resources_.find(&resource);
		const auto known = known_.find(&resource);
		const auto issue = [&](const char* reason)
		{
			// Automatic debug names may be disabled. Keep distinct violations identifiable.
			const auto& name = resource.getName();
			const std::string label = name.empty() ? "Resource #" + std::to_string(resource.getID()) : name;
			for (auto it = graph_.issues.rbegin(); it != graph_.issues.rend() && it->node == node; ++it)
				if (it->resource == label && it->reason == reason) return;
			graph_.issues.push_back({ node, label, reason });
		};
		const bool outside = known != known_.end() && !insideLifetime(known->second);
		if (outside) issue("Outside compiled lifetime");
		if (entry != resources_.end())
		{
			for (auto& use : graph_.nodes[node].accesses)
			{
				if (use.resource != entry->second.index) continue;
				if (state) use.state = state;
				if (writable && !use.write && known != known_.end()) issue("Write declared read-only");
				return;
			}
		}
		if (!outside && known != known_.end()) issue(writable ? "Undeclared write" : "Undeclared read");
		if (entry != resources_.end()) access(node, entry->second.index, true, writable, state);
		else if (writable || known != known_.end())
		{
			const auto id = bind(resource, resource.getName(), nullptr, true);
			access(node, id, true, writable, state);
		}
	}

private:
	struct Interval
	{
		size_t first;
		size_t last;
		size_t previous = SIZE_MAX;
	};

	bool insideLifetime(Interval current) const
	{
		for (;;)
		{
			if (current.first <= position_ && position_ <= current.last) return true;
			if (current.previous == SIZE_MAX) return false;
			current = aliases_[current.previous];
		}
	}

	std::vector<Interval> aliases_;
	Clock::time_point start_{};
	size_t position_ = 0;
	std::unordered_map<const void*, Interval> known_;
	GraphRecording& graph_;
	struct Binding { const void* logical; size_t index; };
	std::unordered_map<const void*, Binding> resources_;
	std::vector<size_t> values_;
};


class TransientResourcePool;

// One direct-queue frame. Readback callbacks run only after its submission.
class FrameRecording final
{
	friend class RenderGraph;

public:
	explicit FrameRecording(TransientResourcePool& pool, GraphRecording* diagnostics = nullptr) : pool_(pool)
	{
		if (diagnostics) program_.emplace(*diagnostics);
	}

	FrameRecording(const FrameRecording&) = delete;
	FrameRecording& operator=(const FrameRecording&) = delete;

	void beginDeclaration()
	{
		failure_ = {};
		if (program_) program_->start();
	}

	// Only static labels survive comparison against the next frame.
	bool fail(std::string_view stage)
	{
		failure_ = stage;
		return false;
	}

	std::string_view failure() const { return failure_; }

	void readback(std::function<void()> callback) { readbacks_.push_back(std::move(callback)); }

	void completeReadbacks()
	{
		for (auto& readback : readbacks_) readback();
		readbacks_.clear();
	}

private:
	TransientResourcePool& pool_;
	std::string_view failure_;
	bool running_ = false;
	std::vector<std::function<void()>> readbacks_;
	std::optional<FrameProgram> program_;
};

}  // namespace render
