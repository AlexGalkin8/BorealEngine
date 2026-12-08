#pragma once

#include <engine/math/matrix.h>
#include <engine/render/interface/common.h>

#include <span>
#include <vector>


namespace asset {
struct LoadedMeshData;
}  // namespace asset


namespace render {

class IBuffer;
class IRenderDevice;
struct StaticMeshDraw;


class PointRsmVisibility final
{
public:
	explicit PointRsmVisibility(IRenderDevice& render_device);

	PointRsmVisibility(const PointRsmVisibility&) = delete;
	PointRsmVisibility& operator=(const PointRsmVisibility&) = delete;

	const IBuffer& getNodes() const;
	const IBuffer& getTriangles() const;
	uint64_t getRevision() const { return revision_; }
	bool update(std::span<const StaticMeshDraw> draws);
	void recordSubmission(FenceValue fence);

	~PointRsmVisibility();

private:
	struct Source
	{
		const asset::LoadedMeshData* mesh;
		math::Matrix4x4 world;

		bool operator==(const Source&) const = default;
	};

	struct Buffers
	{
		IBuffer* nodes = nullptr;
		IBuffer* triangles = nullptr;
		FenceValue last_use = 0;
	};

	void releaseBuffers(const Buffers& buffers);

private:
	IRenderDevice& render_device_;
	std::vector<Source> sources_;
	std::vector<Source> pending_sources_;
	Buffers active_;
	std::vector<Buffers> retired_;
	uint64_t revision_ = 0;
};

}  // namespace render
