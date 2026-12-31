#pragma once

#include "raytracingresources.hpp"
#include "interface/raytracing.h"


namespace render {

// One build attempt. The caller publishes the new geometry only after successful submission.
class RayTracingBuilder final
{
public:
	struct Settings
	{
		ERayTracingBvhMode mode;
		uint32_t cluster_triangles;
		uint32_t leaf_triangles;
		bool allow_reuse;
	};

	RayTracingBuilder(IRenderDevice& device, IRayTracing& tracer, RayTracingResources& resources,
		RayTracingGeometry& geometry, RayTracingSceneGeometry& next);

	bool build(const RayTracingGeometry::Options& options, const Settings& settings, uint64_t version);
#ifndef BOREAL_DEPLOY
	const std::optional<BvhStats>& stats() const { return stats_; }
#endif

private:
	bool canReuseHierarchy() const;
	std::optional<SharedBLASLayout> preparePartition(uint32_t cluster_triangles);
	bool prepareInstances(const SharedBLASLayout& layout, bool native);
	bool prepareFlat();
	bool recordInstances(ICommandList& commands, bool native);
	bool recordFlat(ICommandList& commands, const Settings& settings);
#ifndef BOREAL_DEPLOY
	void collectStats(ERayTracingBvhMode mode, ERayTracingGeometryLod lod);
	std::optional<BvhStats> stats_;
#endif

	IRenderDevice& device_;
	IRayTracing& tracer_;
	IBvhOptimization* optimization_;
	RayTracingResources& resources_;
	RayTracingGeometry& geometry_;
	RayTracingSceneGeometry& next_;
	RayTracingResources::Build build_;
	RayTracingPartition partition_;
	IBuffer* index_buffer_ = nullptr;
	IBuffer* scratch_ = nullptr;
	IBuffer* remap_buffer_ = nullptr;
	IBuffer* blas_vertices_ = nullptr;
	IBuffer* blas_indices_ = nullptr;
	IBuffer* blas_arena_ = nullptr;
	std::vector<uint32_t> indices_;
};

}  // namespace render
