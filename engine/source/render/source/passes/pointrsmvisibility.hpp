#pragma once

#include <engine/render/interface/common.h>

#include <memory>
#include <vector>


namespace geometry {
class Bvh;
}


namespace render {

class IBuffer;
class IRenderDevice;


class PointRsmVisibility final
{
public:
	explicit PointRsmVisibility(IRenderDevice& render_device);

	PointRsmVisibility(const PointRsmVisibility&) = delete;
	PointRsmVisibility& operator=(const PointRsmVisibility&) = delete;

	const IBuffer& getNodes() const;
	const IBuffer& getTriangles() const;
	uint64_t getRevision() const { return revision_; }
	bool update(const std::shared_ptr<const geometry::Bvh>& bvh);
	void recordSubmission(FenceValue fence);

	~PointRsmVisibility();

private:
	struct Buffers
	{
		IBuffer* nodes = nullptr;
		IBuffer* triangles = nullptr;
		FenceValue last_use = 0;
	};

	void releaseBuffers(const Buffers& buffers);

private:
	IRenderDevice& render_device_;
	std::shared_ptr<const geometry::Bvh> uploaded_bvh_;
	Buffers active_;
	std::vector<Buffers> retired_;
	uint64_t revision_ = 0;
};

}  // namespace render
