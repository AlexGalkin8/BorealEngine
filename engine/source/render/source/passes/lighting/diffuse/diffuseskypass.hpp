#pragma once

#include "interface/gpuresourcemanager.h"
#include "passes/lighting/denoising/denoiser.hpp"
#include "raytracing/raytracingscene.hpp"

#include <memory>
#include <optional>


namespace scene { class Camera; }


namespace render {

class IRayTracing;
class AdaptiveRaySampling;
class DiffuseScreenTrace;
struct RayBatchBuffers;
class IPipelineState;
class IRenderDevice;
struct MeshMotionFrame;
struct RenderPassSettings;
struct RayTracingSceneGeometry;


struct DiffuseSkyResult
{
	const ITexture* texture = nullptr;
	SharedPrimaryRays primary;
};


class DiffuseSkyPass final
{
public:
	static std::unique_ptr<DiffuseSkyPass> create(IRenderDevice& device, IRayTracing& tracer);

	DiffuseSkyResult execute(const RayTracingSceneGeometry& geometry, const scene::Camera& camera,
		ITexture& depth, const ITexture& normal, const ITexture& geometric_normal, const ITexture& radiance,
		const ITexture& motion, const MeshMotionFrame& motion_frame, const RenderPassSettings& passes,
		bool share_primary, bool screen_trace, const ITexture* depth_pyramid, const PairedPrimaryRays& paired);
	void recordSubmission(FenceValue fence);
	~DiffuseSkyPass();

private:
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

	DiffuseSkyPass(IRenderDevice& device, IRayTracing& tracer, IPipelineState& generate,
		IPipelineState& resolve, IPipelineState& resample, IPipelineState* adaptive_resolve);
	bool prepareTargets(uint32_t width, uint32_t height, uint32_t trace_width, uint32_t trace_height);
	bool prepareSkyUnpack();
	void waitForLastUse();

private:
	IRenderDevice& device_;
	IRayTracing& tracer_;
	IPipelineState& generate_;
	IPipelineState& resolve_;
	IPipelineState& resample_;
	IPipelineState* adaptive_resolve_;
	std::unique_ptr<AdaptiveRaySampling> adaptive_;
	Denoiser denoiser_{ Denoiser::Signal::kSky };
	std::unique_ptr<DiffuseScreenTrace> screen_trace_;
	bool screen_trace_initialized_ = false;
	IPipelineState* resolve_nrd_ = nullptr;
	bool unpack_initialized_ = false;
	std::optional<SkyHistoryFrame> last_sky_frame_;
	uint32_t history_sample_index_ = 0;
	UniqueTexture irradiance_;
	UniqueTexture filter_target_;
	std::unique_ptr<RayBatchBuffers> trace_buffers_;
	FenceValue last_use_ = 0;
	bool used_this_frame_ = false;
};

}  // namespace render
