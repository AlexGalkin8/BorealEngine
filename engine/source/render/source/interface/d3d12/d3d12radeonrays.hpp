#pragma once

#include <engine/math/matrix.h>
#include <engine/render/raytracestats.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace math { struct AABB; }


namespace render {

class IBuffer;
class ICommandList;
class IRenderDevice;

struct RadeonRaysInstance
{
	IBuffer* geometry;
	math::Matrix4x4 world;
	uint32_t triangle_count = 0;
};

struct RadeonRaysInstanceHitRemap
{
	uint32_t first_triangle;
	uint32_t triangle_count;
	uint32_t mirrored;
	uint32_t uses_primitive_remap = 0;
};

class D3D12RadeonRays final
{
public:
	static std::unique_ptr<D3D12RadeonRays> create(IRenderDevice& render_device);

	bool getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		size_t& result, size_t& scratch) const;

	bool build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		IBuffer& result, IBuffer& scratch);
	bool buildWideBvh(ICommandList& commands, IBuffer& geometry, uint32_t triangle_count, uint32_t width, bool compressed = false);
	bool supportsInstancing() const;
	bool getSceneBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const;
	bool buildScene(ICommandList& commands, std::span<const RadeonRaysInstance> instances, IBuffer& result, IBuffer& scratch,
		IBuffer& hit_remap, IBuffer* primitive_remap = nullptr, uint32_t first_world_instance = UINT32_MAX);
	// Release only after the direct queue has finished using the scene.
	void releaseScene(IBuffer& result);
	bool trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count,
		bool closest_hit, ERayTraceStage stage, uint32_t second_ray_count = 0, uint32_t first_ray = 0,
		ERayTraceStage second_stage = ERayTraceStage::kSpecularPrimary, IBuffer* csm_results = nullptr);
	void setCompactionMode(ERayCompactionMode mode, bool reuse_shadow_visibility);
	void setSortingMode(ERaySortingMode mode);
	void setStaticFastPath(bool enabled);
	void setPackedBvh(bool enabled);
	void setPruneWidePending(bool enabled);
	void setSortingBounds(const math::AABB& bounds);
#ifndef BOREAL_DEPLOY
	void beginStats(bool enabled, uint64_t frame);
	void finishStats();
	const std::optional<RayTraceStats>& getStats() const;
#endif
	void recordSubmission(uint64_t fence);

	~D3D12RadeonRays();

private:
	struct Impl;
	explicit D3D12RadeonRays(std::unique_ptr<Impl> impl);

private:
	std::unique_ptr<Impl> impl_;
};

}  // namespace render
