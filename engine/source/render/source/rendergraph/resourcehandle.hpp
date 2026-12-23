#pragma once

#include <cstddef>
#include <cstdint>


namespace render {
class IBuffer;
class ITexture;
class CompiledRenderGraph;
class RenderGraph;
class TransientResourcePool;


// Identifies a logical resource in one build of a graph. Never owns a GPU resource.
template<class Resource>
class GraphResourceHandle final
{
	friend class RenderGraph;
	friend class CompiledRenderGraph;
	friend class TransientResourcePool;

public:
	GraphResourceHandle() = default;
	bool operator==(const GraphResourceHandle&) const = default;

private:
	GraphResourceHandle(uint64_t build, size_t index)
		: build_(build)
		, index_(index)
	{}

private:
	uint64_t build_ = 0;
	size_t index_ = 0;
};

// A pass-owned result (draw lists, histories or a dynamically selected target).
// The graph tracks its producer and consumers without allocating GPU storage.
struct GraphValue
{
	struct Desc {};
};
using GraphValueHandle = GraphResourceHandle<GraphValue>;
using GraphTextureHandle = GraphResourceHandle<ITexture>;
using GraphBufferHandle = GraphResourceHandle<IBuffer>;

}  // namespace render
