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

	// Keep observable work outside the declared resources, such as timestamp queries.
	void setSideEffect() { pass_.has_side_effects = true; }

	// A single compute dispatch has no internal UAV consumers. The compiler
	// can order its writes at the next boundary instead of after every dispatch.
	void singleDispatch() { pass_.single_dispatch = true; }

	// Skip commands only. The consumer must handle the missing output.
	void when(std::function<bool()> condition) { pass_.condition = std::move(condition); }

	// An explicit state requests an RHI transition before recording the pass.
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
