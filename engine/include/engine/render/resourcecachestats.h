#pragma once

#include <cstdint>


namespace render {

struct ResourceCacheStats
{
	uint64_t models = 0;
	uint64_t textures = 0;
	uint64_t geometry_bytes = 0;
	uint64_t texture_bytes = 0;
	uint64_t model_hits = 0;
	uint64_t model_loads = 0;
	uint64_t texture_hits = 0;
	uint64_t texture_uploads = 0;
	uint64_t evictions = 0;
};

}  // namespace render
