#pragma once

#include "rendergraphpass.hpp"

#include "interface/buffer.h"
#include "interface/texture.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>


namespace render {

// Inclusive positions in the execution schedule, not pass IDs or GPU fences.
struct GraphResourceLifetime
{
	size_t first_use;
	size_t last_use;

	bool operator==(const GraphResourceLifetime&) const = default;
};


// One-based schedule positions per queue. Zero means no dependency.
// These are compile-time ordering proofs, never native fence values.
using GraphQueueClock = std::array<size_t, 3>;

struct GraphQueueStep
{
	ECommandListType queue = ECommandListType::kDirect;
	GraphQueueClock waits{};
	// Known predecessors before this pass, including transitive waits.
	GraphQueueClock completed{};
	bool signal = false;

	bool hasWaits() const { return waits != GraphQueueClock{}; }
};


// One physical GPU resource per slot. Every previous user must precede reuse.
template<class Resource>
struct GraphResourceSlot
{
	typename Resource::Desc desc;
	size_t reserved_through;
	std::optional<EGpuMemoryGroup> group;
	bool exported = false;
	GraphQueueClock last_users{};
	// Accumulate across aliases. The final logical resource may only use Direct.
	bool direct_only = true;
};


// State requests are grouped by scheduled pass and resolved against physical
// slots. The render device resolves actual entry states at queue submission.
enum class EGraphBarrier { kRequire, kReuse, kOrderUav };

template<class Resource>
struct GraphBarrier
{
	GraphResourceHandle<Resource> handle;
	std::optional<EResourceState> entry;
	std::optional<EResourceState> exit;
	EGraphBarrier action = EGraphBarrier::kRequire;
	bool order_at_exit = false;
	size_t chain = 0;
};


template<class Resource>
class GraphBarrierPlan
{
	friend class RenderGraph;
public:
	std::span<const GraphBarrier<Resource>> batch(size_t position) const
	{
		if (offsets_.empty() || position >= offsets_.size() - 1) return {};
		return std::span(steps_).subspan(offsets_[position], offsets_[position + 1] - offsets_[position]);
	}

private:
	std::vector<GraphBarrier<Resource>> steps_;
	std::vector<size_t> offsets_;
};


class CompiledRenderGraph final
{
	friend class RenderGraph;
	friend class TransientResourcePool;

public:
	// Each entry indexes the original RenderGraph::passes() array.
	const std::vector<size_t>& schedule() const & { return schedule_; }
	std::vector<size_t> schedule() && { return std::move(schedule_); }

	bool multiQueue() const { return multi_queue_; }
	std::span<const GraphQueueStep> queueSteps() const { return steps_; }

	bool endsBatch(size_t position) const
	{
		const auto& step = steps_[position];
		return step.signal || position + 1 == steps_.size() || steps_[position + 1].queue != step.queue || steps_[position + 1].hasWaits();
	}

	// No interval for unused resources or handles outside this snapshot.
	std::optional<GraphResourceLifetime> lifetime(GraphTextureHandle handle) const { return lookup(textures_, handle); }
	std::optional<GraphResourceLifetime> lifetime(GraphBufferHandle handle) const { return lookup(buffers_, handle); }

	// Imported and unused resources do not require transient storage.
	std::optional<size_t> slot(GraphTextureHandle handle) const { return lookup(texture_slots_.indices, handle); }
	std::optional<size_t> slot(GraphBufferHandle handle) const { return lookup(buffer_slots_.indices, handle); }

	std::span<const GraphResourceSlot<ITexture>> textureSlots() const { return texture_slots_.slots; }
	std::span<const GraphResourceSlot<IBuffer>> bufferSlots() const { return buffer_slots_.slots; }

	auto textureBarriers(size_t position) const { return texture_barriers_.batch(position); }
	auto bufferBarriers(size_t position) const { return buffer_barriers_.batch(position); }

private:
	GraphBarrierPlan<ITexture> texture_barriers_;
	GraphBarrierPlan<IBuffer> buffer_barriers_;
	using Lifetimes = std::vector<std::optional<GraphResourceLifetime>>;

	template<class Resource>
	struct AllocationPlan
	{
		explicit AllocationPlan(size_t count)
			: indices(count)
		{}

		std::vector<GraphQueueClock> users;
		std::vector<std::optional<size_t>> indices;
		std::vector<GraphResourceSlot<Resource>> slots;
		std::vector<std::pair<size_t, Resource*>> imports;
	};

	CompiledRenderGraph(uint64_t build, size_t texture_count, size_t buffer_count)
		: build_(build)
		, textures_(texture_count)
		, buffers_(buffer_count)
		, texture_slots_(texture_count)
		, buffer_slots_(buffer_count)
	{}

	template<class Value, class Handle>
	std::optional<Value> lookup(const std::vector<std::optional<Value>>& entries, Handle handle) const
	{
		if (handle.build_ != build_ || handle.index_ >= entries.size()) return std::nullopt;
		return entries[handle.index_];
	}

	template<class Handle>
	static void recordUses(Lifetimes& lifetimes, const std::vector<GraphAccess<Handle>>& accesses, size_t position)
	{
		for (const auto& access : accesses)
		{
			auto& interval = lifetimes[access.handle.index_];
			if (!interval)
			{
				interval = GraphResourceLifetime{ position, position };
			}
			else
			{
				if (position > interval->last_use) interval->last_use = position;
			}
		}
	}

	static bool canReuse(const ITexture::Desc&) { return true; }

	static bool canReuse(const IBuffer::Desc& desc)
	{
		// CPU uploads and readbacks can outlive the pass interval on the GPU.
		constexpr auto cpu_access = EBufferUsage::kCpuWrite | EBufferUsage::kCpuRead | EBufferUsage::kCopyUpload | EBufferUsage::kConstant;
		return (desc.usage & cpu_access) == EBufferUsage(0);
	}

	template<class Resource>
	void assignSlot(AllocationPlan<Resource>& plan, size_t index, const typename Resource::Desc& desc,
		size_t first_use, size_t reserved_through, std::optional<EGpuMemoryGroup> group, bool exported)
	{
		const auto users = multi_queue_ ? plan.users[index] : GraphQueueClock{};
		const bool direct_only = !users[static_cast<size_t>(ECommandListType::kCompute)] &&
			!users[static_cast<size_t>(ECommandListType::kCopy)];
		const auto ordered = [&](const GraphQueueClock& last)
		{
			if (!multi_queue_) return true;
			for (size_t q = 0; q < last.size(); ++q)
				if (last[q] > steps_[first_use].completed[q]) return false;
			return true;
		};
		if (canReuse(desc))
		{
			for (size_t i = 0; i < plan.slots.size(); ++i)
			{
				auto& slot = plan.slots[i];
				if (!slot.exported && slot.reserved_through < first_use && slot.desc == desc && slot.group == group &&
					ordered(slot.last_users))
				{
					slot.reserved_through = reserved_through;
					slot.exported = exported;
					slot.last_users = users;
					slot.direct_only &= direct_only;
					plan.indices[index] = i;
					return;
				}
			}
		}
		plan.indices[index] = plan.slots.size();
		plan.slots.push_back({ desc, reserved_through, group, exported, users, direct_only });
	}

private:
	uint64_t build_;
	uint64_t revision_ = 0;
	std::vector<size_t> schedule_;
	bool multi_queue_ = false;
	std::vector<GraphQueueStep> steps_;
	Lifetimes textures_;
	Lifetimes buffers_;
	AllocationPlan<ITexture> texture_slots_;
	AllocationPlan<IBuffer> buffer_slots_;
};

}  // namespace render
