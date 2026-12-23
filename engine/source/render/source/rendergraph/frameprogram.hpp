#pragma once

#include "interface/texture.h"
#include "interface/buffer.h"

#include <engine/render/passmapresources.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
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

	size_t begin(const std::string& name, bool group, size_t position, size_t access_count)
	{
		position_ = position;
		const size_t index = graph_.nodes.size();
		graph_.nodes.push_back({ name, {}, group });
		graph_.nodes.back().accesses.reserve(access_count);
		return index;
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
			info.transient = !external;
			if constexpr (requires { resource.getWidth(); })
			{
				info.width = resource.getWidth();
				info.height = resource.getHeight();
			}
			else info.bytes = resource.getDesc().size;
		}
		return entry->second.index;
	}

	void access(size_t node, size_t resource, bool read, bool write)
	{
		graph_.resources[resource].last = node;
		auto& uses = graph_.nodes[node].accesses;
		for (auto& use : uses)
		{
			if (use.resource != resource) continue;
			use.read |= read;
			use.write |= write;
			return;
		}
		uses.push_back({ resource, read, write });
	}

	// Check the original declaration before enriching diagnostics with private
	// history, material and SDK resources outside the transient allocator.
	template<class Resource>
	void binding(size_t node, Resource& resource, bool writable)
	{
		const auto entry = resources_.find(&resource);
		const auto known = known_.find(&resource);
		const auto issue = [&](const char* reason)
		{
			for (auto it = graph_.issues.rbegin(); it != graph_.issues.rend() && it->node == node; ++it)
				if (it->resource == resource.getName() && it->reason == reason) return;
			graph_.issues.push_back({ node, resource.getName(), reason });
		};
		const bool outside = known != known_.end() && !insideLifetime(known->second);
		if (outside) issue("Outside compiled lifetime");
		if (entry != resources_.end())
		{
			for (const auto& use : graph_.nodes[node].accesses)
			{
				if (use.resource != entry->second.index) continue;
				if (writable && !use.write && known != known_.end()) issue("Write declared read-only");
				return;
			}
		}
		if (!outside && known != known_.end()) issue(writable ? "Undeclared write" : "Undeclared read");
		if (entry != resources_.end()) access(node, entry->second.index, true, writable);
		else if (writable || known != known_.end())
		{
			const auto id = bind(resource, resource.getName(), nullptr, true);
			access(node, id, true, writable);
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
		if (program_) program_->start();
	}

	void readback(std::function<void()> callback) { readbacks_.push_back(std::move(callback)); }

	void completeReadbacks()
	{
		for (auto& readback : readbacks_) readback();
		readbacks_.clear();
	}

private:
	TransientResourcePool& pool_;
	bool running_ = false;
	std::vector<std::function<void()>> readbacks_;
	std::optional<FrameProgram> program_;
};

}  // namespace render
