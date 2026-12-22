#pragma once

#include "rendergraphpass.hpp"

#include "interface/buffer.h"
#include "interface/texture.h"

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


// One physical RHI object per slot in a serial execution schedule.
template<class Resource>
struct GraphResourceSlot
{
	typename Resource::Desc desc;
	size_t reserved_through;
	std::optional<EGpuMemoryGroup> group;
	bool exported = false;
};


// State requests are grouped by scheduled pass and resolved against physical
// slots. The direct queue still owns the actual entry state of imported resources.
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
	static void assignSlot(AllocationPlan<Resource>& plan, size_t index, const typename Resource::Desc& desc,
		size_t first_use, size_t reserved_through, std::optional<EGpuMemoryGroup> group, bool exported)
	{
		if (canReuse(desc))
		{
			for (size_t i = 0; i < plan.slots.size(); ++i)
			{
				auto& slot = plan.slots[i];
				if (!slot.exported && slot.reserved_through < first_use && slot.desc == desc && slot.group == group)
				{
					slot.reserved_through = reserved_through;
					slot.exported = exported;
					plan.indices[index] = i;
					return;
				}
			}
		}
		plan.indices[index] = plan.slots.size();
		plan.slots.push_back({ desc, reserved_through, group, exported });
	}

private:
	uint64_t build_;
	uint64_t revision_ = 0;
	std::vector<size_t> schedule_;
	Lifetimes textures_;
	Lifetimes buffers_;
	AllocationPlan<ITexture> texture_slots_;
	AllocationPlan<IBuffer> buffer_slots_;
};

}  // namespace render
