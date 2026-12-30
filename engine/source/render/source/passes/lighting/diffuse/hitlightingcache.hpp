#pragma once

#include "interface/gpuresourcemanager.h"
#include "tracingcache.hpp"

#include <cstdint>

namespace render {

class ICommandList;
class IPipelineState;
class IRenderDevice;

// Frame-local incident diffuse samples and visibility shared by the diffuse and specular paths.
class HitLightingCache final
{
public:
	bool prepare(IRenderDevice& device, bool shared, bool local);
	void recordSubmission(DeferredReleaseQueue& releases, FenceValue fence);
	bool publishesEntries() const { return publish_; }
	bool begin(ICommandList& commands);
	bool query(ICommandList& commands, IBuffer& rays, IBuffer& hits, IBuffer& vertices, IBuffer& specular_weights, IBuffer& results,
		uint32_t first_ray, uint32_t ray_count) const;
	uint32_t mask() const { return kCapacity - 1; }
	IBuffer& owners() const { return *owners_; }
	IBuffer& entries() const { return *entries_; }

private:
	static constexpr uint32_t kCapacity = 1u << 20;
	IPipelineState* query_ = nullptr;
	bool publish_ = false;
	TracingCacheLifetime owners_lifetime_;
	TracingCacheLifetime entries_lifetime_;
	UniqueBuffer owners_;
	UniqueBuffer entries_;
};

}  // namespace render
