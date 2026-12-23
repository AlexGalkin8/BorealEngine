#pragma once

#include "resourcehandle.hpp"

#include "interface/commandlist.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>


namespace render {
class RenderGraphContext;


template<class Handle>
struct GraphAccess
{
	Handle handle;
	bool read = false;
	bool write = false;
	std::optional<EResourceState> state;
	std::optional<EResourceState> final_state;
};


struct RenderGraphPass
{
	using Execute = std::function<void(RenderGraphContext&)>;

	std::string name;
	ECommandListType queue = ECommandListType::kDirect;
	std::vector<GraphAccess<GraphTextureHandle>> textures;
	std::vector<GraphAccess<GraphBufferHandle>> buffers;
	// Indices of earlier passes that must finish before this pass can run.
	std::vector<size_t> dependencies;
	std::vector<GraphAccess<GraphValueHandle>> values;
	std::function<void()> group;
	bool has_side_effects = false;
	bool single_dispatch = false;
	bool parallel_recording = false;
	bool allow_async_crossing = false;
	std::optional<GraphTextureHandle> overlap_target;
	std::function<size_t()> raster_lists;
	std::function<bool()> condition;
	Execute execute;
};

}  // namespace render
