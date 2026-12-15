#pragma once

#include <engine/math/matrix.h>
#include <engine/render/interface/renderdevice.h>

#include <memory>
#include <span>


namespace render {

class ITexture;
struct StaticMeshDraw;


class DiffuseSkyBrixelizer
{
public:
	static bool isAvailable();
	static std::unique_ptr<DiffuseSkyBrixelizer> create(IRenderDevice& device);

	bool execute(std::span<const StaticMeshDraw> draws, uint64_t geometry_version, const math::Matrix4x4& inverse_view_projection,
		const math::Vector3& camera_position, ITexture& depth, const ITexture& normal, const ITexture& geometric_normal,
		const ITexture& radiance, ITexture& output, uint32_t rays_per_pixel, float trace_distance);
	void recordSubmission(FenceValue fence);

	~DiffuseSkyBrixelizer();

private:
	struct Impl;
	explicit DiffuseSkyBrixelizer(std::unique_ptr<Impl> impl);

private:
	std::unique_ptr<Impl> impl_;
};

}  // namespace render
