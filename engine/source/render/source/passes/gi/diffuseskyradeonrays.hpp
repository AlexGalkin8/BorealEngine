#pragma once

#include "interface/common.h"

#include <memory>
#include <optional>


namespace scene { class Camera; }


namespace render {

class D3D12RadeonRays;
class IBuffer;
class IPipelineState;
class NrdDiffuseDenoiser;
class IRenderDevice;
class ITexture;
struct MeshMotionFrame;
struct RenderPassSettings;
struct RadeonRaysSceneGeometry;
struct SharedPrimaryRays;


class DiffuseSkyRadeonRays final
{
public:
	static std::unique_ptr<DiffuseSkyRadeonRays> create(IRenderDevice& device, D3D12RadeonRays& tracer);

	const ITexture* execute(const RadeonRaysSceneGeometry& geometry, const scene::Camera& camera,
		ITexture& depth, const ITexture& normal, const ITexture& geometric_normal, const ITexture& radiance, ITexture& output,
		uint32_t rays_per_pixel, float trace_distance, const ITexture& motion, const MeshMotionFrame& motion_frame,
		const RenderPassSettings& passes, bool share_primary, SharedPrimaryRays& primary);
	void recordSubmission(FenceValue fence);
	~DiffuseSkyRadeonRays();

private:
	struct Buffers;

	struct SkyHistoryFrame
	{
		uint64_t geometry_version;
		internal::ResourceID environment;
		uint32_t frame_index;
		uint32_t rays_per_pixel;
		float trace_distance;
		uint32_t jitter;
		uint32_t receiver_stride;
		bool shared_primary;
		bool operator==(const SkyHistoryFrame&) const = default;
	};

	DiffuseSkyRadeonRays(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& generate,
		IPipelineState& resolve, IPipelineState& resolve_shared, IPipelineState& clip_shared, IPipelineState& upsample);
	bool prepareRayBuffers(uint32_t ray_count, uint32_t shared_count);
	bool prepareFilterTarget(uint32_t width, uint32_t height, const ITexture& output);
	bool prepareNrd(uint32_t width, uint32_t height);
	void waitForLastUse();

private:
	IRenderDevice& device_;
	D3D12RadeonRays& tracer_;
	IPipelineState& generate_;
	IPipelineState& resolve_;
	IPipelineState& resolve_shared_;
	IPipelineState& clip_shared_;
	IPipelineState& upsample_;
	std::unique_ptr<NrdDiffuseDenoiser> nrd_;
	IPipelineState* resolve_nrd_ = nullptr;
	bool nrd_initialized_ = false;
	std::optional<SkyHistoryFrame> last_sky_frame_;
	uint32_t history_sample_index_ = 0;
	ITexture* filter_target_ = nullptr;
	std::unique_ptr<Buffers> trace_buffers_;
	IBuffer* rays_ = nullptr;
	IBuffer* hits_ = nullptr;
	IBuffer* trace_scratch_ = nullptr;
	IBuffer* shared_rays_ = nullptr;
	IBuffer* shared_hits_ = nullptr;
	uint32_t ray_capacity_ = 0;
	uint32_t shared_capacity_ = 0;
	FenceValue last_use_ = 0;
	bool used_this_frame_ = false;
};

}  // namespace render
