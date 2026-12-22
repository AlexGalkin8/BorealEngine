#pragma once

#include "compiledrendergraph.hpp"

#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"

#include <algorithm>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>


namespace render {

// Render thread, direct queue only. Each recording batch ends with its final
// submission fence. Discard a batch only if none of its commands can execute.
class TransientResourcePool final
{
	friend class RenderGraph;
	template<class Owner> struct Storage;

public:
	// Ordered reuse is restricted to GPU-only slots in graphs submitted to this same direct queue.
	enum class Reuse { kCompleted, kDirectQueue };

	explicit TransientResourcePool(IRenderDevice& device, EGpuMemoryGroup group = EGpuMemoryGroup::kFrame,
		Reuse reuse = Reuse::kCompleted)
		: device_(device)
		, group_(group)
		, reuse_(reuse)
	{}

	TransientResourcePool(const TransientResourcePool&) = delete;
	TransientResourcePool& operator=(const TransientResourcePool&) = delete;

	~TransientResourcePool()
	{
		discardRecording();
		retireAll();
	}

	// Call between batches on resize. In-flight objects remain owned by the release queue.
	void retireAll()
	{
		if (active_build_ || textures_.busy() || buffers_.busy()) return;
		auto& releases = device_.getResourceManager().deferredReleases();
		for (auto& entry : textures_.entries) releases.retire(std::move(entry.owner), entry.last_use);
		for (auto& entry : buffers_.entries) releases.retire(std::move(entry.owner), entry.last_use);
		textures_.entries.clear();
		buffers_.entries.clear();
	}

	// One active graph per pool. Acquire the entire batch before recording any commands.
	[[nodiscard]] bool allocate(const CompiledRenderGraph& graph)
	{
		if (active_build_ || textures_.busy() || buffers_.busy()) return false;
		if (!bindPlan(graph, *this))
		{
			discardRecording();
			return false;
		}
		active_build_ = graph.build_;
		return true;
	}

	// Borrowed until submission or discard. Only use a handle inside its scheduled interval.
	ITexture* getTexture(GraphTextureHandle handle) const { return lookup(textures_, handle); }
	IBuffer* getBuffer(GraphBufferHandle handle) const { return lookup(buffers_, handle); }

	[[nodiscard]] ITexture* acquireTexture(const ITexture::Desc& desc) { return acquire(textures_, desc); }
	[[nodiscard]] IBuffer* acquireBuffer(const IBuffer::Desc& desc) { return acquire(buffers_, desc); }

	void recordSubmission(FenceValue fence)
	{
		if (reuse_ == Reuse::kDirectQueue) trim();
		if (fence) finish(fence);
	}

	void discardRecording() { finish(0); }

	void trim()
	{
		const auto idle = [this](const auto& entry)
		{
			return !entry.recording && complete(entry.last_use);
		};
		std::erase_if(textures_.entries, idle);
		std::erase_if(buffers_.entries, idle);
	}

private:
	template<class Owner>
	struct Storage
	{
		using Resource = typename Owner::element_type;

		struct Entry
		{
			Owner owner;
			FenceValue last_use;
			bool recording;
			EGpuMemoryGroup group;
		};

		bool busy() const
		{
			return std::any_of(entries.begin(), entries.end(), [](const Entry& entry) { return entry.recording; });
		}

		void finish(FenceValue fence)
		{
			bindings.clear();
			slots.clear();
			for (auto& entry : entries)
			{
				if (entry.recording && fence) entry.last_use = fence;
				entry.recording = false;
			}
		}

		std::vector<Entry> entries;
		std::vector<Resource*> bindings;
		std::vector<Resource*> slots;
	};

	bool complete(FenceValue fence) const { return !fence || device_.isDirectQueueComplete(fence); }

	UniqueTexture create(const ITexture::Desc& desc, EGpuMemoryGroup group)
	{
		return device_.getResourceManager().createUniqueTexture(desc, group);
	}

	UniqueBuffer create(const IBuffer::Desc& desc, EGpuMemoryGroup group)
	{
		return device_.getResourceManager().createUniqueBuffer(desc, group);
	}

	template<class Owner>
	typename Owner::element_type* acquire(Storage<Owner>& storage, const typename Storage<Owner>::Resource::Desc& desc,
		bool ordered = false, std::optional<EGpuMemoryGroup> requested = {})
	{
		const auto group = requested.value_or(group_);
		for (auto& entry : storage.entries)
		{
			if (!entry.recording && group == entry.group && entry.owner->getDesc() == desc && (ordered || complete(entry.last_use)))
			{
				entry.recording = true;
				return entry.owner.get();
			}
		}

		Owner owner = create(desc, group);
		if (!owner) return nullptr;
		storage.entries.push_back({ std::move(owner), 0, true, group });
		return storage.entries.back().owner.get();
	}

	bool bindPlan(const CompiledRenderGraph& graph, TransientResourcePool& view)
	{
		return bind(textures_, graph.texture_slots_, view.textures_, view.group_) &&
			bind(buffers_, graph.buffer_slots_, view.buffers_, view.group_);
	}

	template<class Owner>
	bool bind(Storage<Owner>& storage, const CompiledRenderGraph::AllocationPlan<typename Owner::element_type>& plan,
		Storage<Owner>& view, EGpuMemoryGroup group)
	{
		using Resource = typename Owner::element_type;
		// Acquire once per physical slot. Multiple logical indices may refer to the same object.
		auto& slots = view.slots;
		while (slots.size() < plan.slots.size())
		{
			const auto& slot = plan.slots[slots.size()];
			Resource* resource = acquire(storage, slot.desc,
				reuse_ == Reuse::kDirectQueue && CompiledRenderGraph::canReuse(slot.desc), slot.group.value_or(group));
			if (!resource) return false;
			slots.push_back(resource);
		}

		view.bindings.resize(plan.indices.size());
		for (size_t i = 0; i < plan.indices.size(); ++i)
		{
			if (plan.indices[i]) view.bindings[i] = slots[*plan.indices[i]];
		}
		for (const auto& [index, resource] : plan.imports)
		{
			view.bindings[index] = resource;
		}
		return true;
	}

	template<class Owner>
	typename Owner::element_type* lookup(const Storage<Owner>& storage, GraphResourceHandle<typename Owner::element_type> handle) const
	{
		if (handle.build_ != active_build_ || handle.index_ >= storage.bindings.size()) return nullptr;
		return storage.bindings[handle.index_];
	}

	void finish(FenceValue fence)
	{
		textures_.finish(fence);
		buffers_.finish(fence);
		active_build_ = 0;
	}

private:
	IRenderDevice& device_;
	EGpuMemoryGroup group_;
	Reuse reuse_;
	uint64_t active_build_ = 0;
	Storage<UniqueTexture> textures_;
	Storage<UniqueBuffer> buffers_;
};

}  // namespace render
