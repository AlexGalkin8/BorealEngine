#pragma once

#include "rendergraphpass.hpp"

#include <utility>


namespace render {

// Only valid during setup. Reading and writing the same resource consumes
// its previous contents and produces new contents in a single pass.
class RenderGraphBuilder final
{
	friend class RenderGraph;

public:
	RenderGraphBuilder(const RenderGraphBuilder&) = delete;
	RenderGraphBuilder& operator=(const RenderGraphBuilder&) = delete;

	void read(GraphValueHandle handle) { access(pass_.values, handle).read = true; }
	void read(GraphTextureHandle handle) { access(pass_.textures, handle).read = true; }
	void read(GraphBufferHandle handle) { access(pass_.buffers, handle).read = true; }

	// Write alone replaces the entire resource. Also declare a read for loads,
	// blending and partial updates that preserve previous contents.
	void write(GraphValueHandle handle) { access(pass_.values, handle).write = true; }
	void write(GraphTextureHandle handle) { access(pass_.textures, handle).write = true; }
	void write(GraphBufferHandle handle) { access(pass_.buffers, handle).write = true; }

	// External consumers such as Present require a specific exit state.
	void finish(GraphTextureHandle handle, EResourceState state)
	{
		auto& use = access(pass_.textures, handle);
		if (!use.write) valid_ = false;
		assign(use.final_state, state);
	}

	// Non-graphics queues are opt-in. The callback must use commands legal on that queue.
	void setQueue(ECommandListType queue) { pass_.queue = queue; }

	// Keep observable work outside the declared resources, such as timestamp queries.
	void setSideEffect() { pass_.has_side_effects = true; }

	// A single compute dispatch has no internal UAV consumers. The compiler
	// can order its writes at the next boundary instead of after every dispatch.
	void singleDispatch() { pass_.single_dispatch = true; }

	// Opt in only if captured CPU state and private resources are independent of
	// other passes except for declared dependencies. Never submit or wait in the callback.
	void allowParallelRecording() { pass_.parallel_recording = true; }

	// CPU groups are scheduling boundaries unless independent async work can bypass them.
	void allowAsyncCrossing() { pass_.allow_async_crossing = true; }

	// Opt in only when CPU captures and the condition can run before the target writer.
	void overlapWithWriter(GraphTextureHandle target) { pass_.overlap_target = target; }

	// Split one raster pass into ordered draw ranges. All lists bind the same
	// attachments, only the first clears them. No UAVs or exit transitions.
	void splitRaster(std::function<size_t()> lists) { pass_.raster_lists = std::move(lists); }

	// Skip commands only. The consumer must handle the missing output.
	void when(std::function<bool()> condition) { pass_.condition = std::move(condition); }

	// An explicit state requests a resource transition before recording the pass.
	template<class Handle>
	void read(Handle handle, EResourceState state)
	{
		read(handle);
		setState(handle, state);
	}

	template<class Handle>
	void write(Handle handle, EResourceState state)
	{
		write(handle);
		setState(handle, state);
	}

private:
	void setState(GraphTextureHandle handle, EResourceState state) { assign(access(pass_.textures, handle).state, state); }
	void setState(GraphBufferHandle handle, EResourceState state) { assign(access(pass_.buffers, handle).state, state); }

	void assign(std::optional<EResourceState>& current, EResourceState state)
	{
		if (current && *current != state) valid_ = false;
		current = state;
	}

	explicit RenderGraphBuilder(RenderGraphPass& pass)
		: pass_(pass)
	{}

	template<class Handle>
	static GraphAccess<Handle>& access(std::vector<GraphAccess<Handle>>& accesses, Handle handle)
	{
		for (auto& entry : accesses)
		{
			if (entry.handle == handle) return entry;
		}
		return accesses.emplace_back(GraphAccess<Handle>{ handle });
	}

private:
	RenderGraphPass& pass_;
	bool valid_ = true;
};

}  // namespace render
