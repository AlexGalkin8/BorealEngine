#pragma once

#include <span>


namespace render {

class D3D12CommandList;
class IPipelineState;
struct RayTracingInstance;
struct RayTracingInstanceHitRemap;
struct RayTracingSurfaceUpdates;


// Both TLAS backends shade the same world-space surface buffers after a rigid instance update.
bool validateRaySurfaceUpdates(const RayTracingSurfaceUpdates& surfaces, std::span<const RayTracingInstanceHitRemap> remap);
void recordRaySurfaceUpdates(D3D12CommandList& commands, IPipelineState& pipeline, const RayTracingSurfaceUpdates& surfaces,
	std::span<const RayTracingInstance> instances, std::span<const RayTracingInstanceHitRemap> remap);

}  // namespace render
