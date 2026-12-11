#pragma once

#include "rsmvisibilitygeometry.hpp"

#include <engine/render/interface/common.h>

#include <memory>
#include <span>
#include <vector>


namespace scene {
struct StaticMeshChanges;
}


namespace render {

class IBuffer;
class IRenderDevice;
class IPipelineState;


class PointRsmVisibility final
{
public:
	PointRsmVisibility(IRenderDevice& render_device, IPipelineState& refit_pipeline);

	PointRsmVisibility(const PointRsmVisibility&) = delete;
	PointRsmVisibility& operator=(const PointRsmVisibility&) = delete;

	const IBuffer& getNodes() const;
	const IBuffer& getTriangles() const;
	const IBuffer& getBlasNodes() const;
	const IBuffer& getInstances() const;
	uint64_t getRevision() const { return revision_; }
	bool update(const scene::Scene* scene);
	void recordSubmission(FenceValue fence);

	~PointRsmVisibility();

private:
	struct Buffers
	{
		IBuffer* tlas = nullptr;
		IBuffer* triangles = nullptr;
		IBuffer* blas = nullptr;
		IBuffer* instances = nullptr;
		FenceValue last_use = 0;
	};

	bool uploadGeometry(const RsmVisibilityGeometry& geometry, const RsmVisibilityMeshCache& cache, bool replace_blas);
	bool refit(std::span<const RsmBvhTransformUpdate> updates);
	void releaseBuffers(const Buffers& buffers);

private:
	IRenderDevice& render_device_;
	IPipelineState& refit_pipeline_;
	std::weak_ptr<const scene::StaticMeshChanges> changes_;
	RsmVisibilityGeometry geometry_;
	RsmVisibilityMeshCache mesh_cache_;
	Buffers active_;
	std::vector<Buffers> retired_;
	uint64_t scene_revision_ = 0;
	uint64_t geometry_revision_ = 0;
	uint64_t revision_ = 0;
	size_t uploaded_blas_count_ = 0;
	bool visibility_enabled_ = false;
	bool world_fallback_ = false;
};

}  // namespace render
