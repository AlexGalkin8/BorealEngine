#pragma once

#include "d3d12dxrblaslayout.hpp"
#include "interface/gpuresourcemanager.h"
#include "interface/raytracing.h"

#include <unordered_map>
#include <vector>


namespace render {

class D3D12RenderDevice;


// The caller owns BLAS and TLAS storage through the last Direct submission using the scene.
// Instance uploads belong to the recording list. Only update scratch persists in the backend.
class D3D12DxrAcceleration final
{
public:
	// Remap buffers are borrowed from the same scene owner as the TLAS.
	struct Bindings
	{
		IBuffer* hit_remap = nullptr;
		IBuffer* primitive_remap = nullptr;
		uint32_t instance_count = 0;
	};

public:
	explicit D3D12DxrAcceleration(D3D12RenderDevice& device) : device_(device) {}
	~D3D12DxrAcceleration();
	D3D12DxrAcceleration(const D3D12DxrAcceleration&) = delete;
	D3D12DxrAcceleration& operator=(const D3D12DxrAcceleration&) = delete;

	bool getBLASBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		size_t& result, size_t& scratch) const;
	bool buildBLAS(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		IBuffer& result, IBuffer& scratch, size_t result_offset = 0);
	bool getTLASBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const;
	bool buildTLAS(ICommandList& commands, std::span<const RayTracingInstance> instances, IBuffer& result, IBuffer& scratch,
		IBuffer* hit_remap = nullptr, IBuffer* primitive_remap = nullptr);
	bool updateTLAS(ICommandList& commands, IBuffer& scene, std::span<const RayTracingInstance> instances);
	const Bindings* find(IBuffer& scene) const;
#ifndef BOREAL_DEPLOY
	const IBuffer* getUpdateScratch(IBuffer& scene) const;
#endif
	// Only after the last use of this TLAS completes or its recording is discarded.
	void releaseScene(IBuffer& scene);
	void recordSubmission(FenceValue fence);

private:
	struct Scene
	{
		Bindings bindings;
		std::vector<D3D12DxrInstanceRef> instances;
		size_t update_bytes = 0;
		UniqueBuffer update_scratch;
	};

	D3D12RenderDevice& device_;
	std::unordered_map<IBuffer*, Scene> scenes_;
	FenceValue last_submission_ = 0;
};

}  // namespace render
