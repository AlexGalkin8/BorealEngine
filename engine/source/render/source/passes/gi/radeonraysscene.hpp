#pragma once

#include "interface/common.h"
#include "interface/commandlist.h"

#include <engine/math/aabb.h>

#include <memory>
#include <span>
#include <vector>


namespace render {

class D3D12RadeonRays;
class IBuffer;
class IRenderDevice;
class ITexture;
struct StaticMeshDraw;

struct SharedPrimaryRays
{
	IBuffer* rays = nullptr;
	IBuffer* hits = nullptr;

	explicit operator bool() const { return rays && hits; }
};

struct RadeonRaysSceneGeometry
{
	IBuffer* bvh = nullptr;
	IBuffer* vertices = nullptr;
	IBuffer* triangles = nullptr;
	IBuffer* materials = nullptr;
	IBuffer* surface_vertices = nullptr;
	std::vector<DescriptorResource> textures;
	math::AABB bounds;
	float trace_distance = 0.0f;
	uint32_t vertex_count = 0;
	uint64_t version = 0;
};

// Owns the world-space triangle snapshot shared by Radeon Rays lighting passes.
class RadeonRaysScene final
{
public:
	static std::unique_ptr<RadeonRaysScene> create(IRenderDevice& device);
	~RadeonRaysScene();

	// The white texture opts into the surface data required to shade closest hits.
	bool prepare(std::span<const StaticMeshDraw> draws, uint64_t version, const ITexture* white_texture = nullptr);
	void recordSubmission(FenceValue fence);

	D3D12RadeonRays& tracer() const { return *tracer_; }
	const RadeonRaysSceneGeometry& geometry() const { return geometry_; }

private:
	struct Buffers;
	struct RetiredBuffers
	{
		std::unique_ptr<Buffers> buffers;
		FenceValue fence = 0;
	};

	RadeonRaysScene(IRenderDevice& device, std::unique_ptr<D3D12RadeonRays> tracer);
	bool build(std::span<const StaticMeshDraw> draws, uint64_t version, const ITexture* white_texture, bool build_bvh);

	IRenderDevice& device_;
	std::unique_ptr<D3D12RadeonRays> tracer_;
	RadeonRaysSceneGeometry geometry_;
	std::unique_ptr<Buffers> bvh_buffers_;
	std::unique_ptr<Buffers> surface_buffers_;
	std::vector<RetiredBuffers> retired_;
	FenceValue last_fence_ = 0;
};

}  // namespace render
