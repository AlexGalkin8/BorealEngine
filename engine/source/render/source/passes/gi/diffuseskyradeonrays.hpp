#pragma once

#include "interface/common.h"

#include <memory>
#include <optional>


namespace scene { class Camera; }


namespace render {

class D3D12RadeonRays;
class AdaptiveRaySampling;
class DiffuseScreenTrace;
class IBuffer;
class IPipelineState;
class NrdDenoiser;
class IRenderDevice;
class ITexture;
struct MeshMotionFrame;
struct RenderPassSettings;
struct RadeonRaysSceneGeometry;
struct SharedPrimaryRays;
struct PairedPrimaryRays;


class DiffuseSkyRadeonRays final
{
public:
	static std::unique_ptr<DiffuseSkyRadeonRays> create(IRenderDevice& device, D3D12RadeonRays& tracer);

	const ITexture* execute(const RadeonRaysSceneGeometry& geometry, const scene::Camera& camera,
		ITexture& depth, const ITexture& normal, const ITexture& geometric_normal, const ITexture& radiance, ITexture& output,
		const ITexture& motion, const MeshMotionFrame& motion_frame, const RenderPassSettings& passes,
		bool share_primary, bool screen_trace, const ITexture* depth_pyramid, const PairedPrimaryRays& paired, SharedPrimaryRays& primary);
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
		uint32_t width;
		uint32_t height;
		float screen_distance;
		bool hierarchical_screen_trace;
		uint32_t adaptive_block_size;
		bool operator==(const SkyHistoryFrame&) const = default;
	};

	DiffuseSkyRadeonRays(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& generate,
		IPipelineState& resolve, IPipelineState& resample, IPipelineState* adaptive_resolve);
	bool prepareRayBuffers(uint32_t ray_count);
	bool prepareFilterTarget(uint32_t width, uint32_t height, const ITexture& output);
	bool prepareNrd(uint32_t width, uint32_t height);
	void waitForLastUse();

private:
	IRenderDevice& device_;
	D3D12RadeonRays& tracer_;
	IPipelineState& generate_;
	IPipelineState& resolve_;
	IPipelineState& resample_;
	IPipelineState* adaptive_resolve_;
	std::unique_ptr<AdaptiveRaySampling> adaptive_;
	std::unique_ptr<NrdDenoiser> nrd_;
	std::unique_ptr<DiffuseScreenTrace> screen_trace_;
	bool screen_trace_initialized_ = false;
	IPipelineState* resolve_nrd_ = nullptr;
	bool nrd_initialized_ = false;
	std::optional<SkyHistoryFrame> last_sky_frame_;
	uint32_t history_sample_index_ = 0;
	ITexture* filter_target_ = nullptr;
	std::unique_ptr<Buffers> trace_buffers_;
	IBuffer* rays_ = nullptr;
	IBuffer* hits_ = nullptr;
	uint32_t ray_capacity_ = 0;
	FenceValue last_use_ = 0;
	bool used_this_frame_ = false;
};

}  // namespace render
