#pragma once

#include "interface/common.h"

#include <engine/math/matrix.h>

#include <memory>
#include <span>


namespace render {

class D3D12RadeonRays;
class IBuffer;
class IPipelineState;
class IRenderDevice;
class ITexture;
struct StaticMeshDraw;


class DiffuseSkyRadeonRays final
{
public:
	static std::unique_ptr<DiffuseSkyRadeonRays> create(IRenderDevice& device);

	bool execute(std::span<const StaticMeshDraw> draws, uint64_t geometry_version, const math::Matrix4x4& inverse_view_projection,
		ITexture& depth, const ITexture& normal, const ITexture& geometric_normal, const ITexture& radiance, ITexture& output,
		uint32_t rays_per_pixel, float trace_distance);
	void recordSubmission(FenceValue fence);
	~DiffuseSkyRadeonRays();

private:
	struct Buffers;

	DiffuseSkyRadeonRays(IRenderDevice& device, std::unique_ptr<D3D12RadeonRays> tracer, IPipelineState& generate,
		IPipelineState& resolve);
	bool prepareGeometry(std::span<const StaticMeshDraw> draws, uint64_t geometry_version);
	bool prepareRayBuffers(uint32_t ray_count);
	void waitForLastUse();

private:
	IRenderDevice& device_;
	std::unique_ptr<D3D12RadeonRays> tracer_;
	IPipelineState& generate_;
	IPipelineState& resolve_;
	std::unique_ptr<Buffers> geometry_buffers_;
	std::unique_ptr<Buffers> build_buffers_;
	std::unique_ptr<Buffers> trace_buffers_;
	IBuffer* geometry_ = nullptr;
	IBuffer* rays_ = nullptr;
	IBuffer* hits_ = nullptr;
	IBuffer* trace_scratch_ = nullptr;
	uint64_t geometry_revision_ = UINT64_MAX;
	uint32_t ray_capacity_ = 0;
	FenceValue last_use_ = 0;
	FenceValue build_fence_ = 0;
	bool used_this_frame_ = false;
};

}  // namespace render
