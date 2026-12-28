#pragma once

#include "interface/gpuresourcemanager.h"

#include <cstdint>
#include <memory>

namespace render {

class ICommandList;
class IPipelineState;
class IRenderDevice;

// Frame-local incident diffuse samples and visibility shared by the diffuse and specular paths.
class HitLightingCache final
{
public:
	static std::unique_ptr<HitLightingCache> create(IRenderDevice& device);
	HitLightingCache(const HitLightingCache&) = delete;
	HitLightingCache& operator=(const HitLightingCache&) = delete;
	bool begin(ICommandList& commands);
	bool query(ICommandList& commands, IBuffer& rays, IBuffer& hits, IBuffer& vertices, IBuffer& specular_weights, IBuffer& results,
		uint32_t first_ray, uint32_t ray_count) const;
	uint32_t mask() const { return kCapacity - 1; }
	IBuffer& owners() const { return *owners_; }
	IBuffer& entries() const { return *entries_; }

private:
	explicit HitLightingCache(IPipelineState& query);

private:
	static constexpr uint32_t kCapacity = 1u << 20;
	IPipelineState& query_;
	UniqueBuffer owners_;
	UniqueBuffer entries_;
};

}  // namespace render
