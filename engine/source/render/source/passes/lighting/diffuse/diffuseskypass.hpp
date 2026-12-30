#pragma once

#include "rendergraph/transientresourcepool.hpp"

#include "interface/gpuresourcemanager.h"
#include "passes/lighting/denoising/denoiser.hpp"
#include "raytracing/raytracingscene.hpp"

#include <functional>
#include <memory>
#include <optional>


namespace scene { class Camera; }


namespace render {
struct GiGraph;

class IRayTracing;
class AdaptiveRaySampling;
class DiffuseScreenTrace;
class IPipelineState;
class IRenderDevice;
struct MeshMotionFrame;
struct RenderPassSettings;
struct RayTracingSceneGeometry;


// Declaration-only callbacks. A shared window must be consumed by GI before
// the next window reuses its buffers. Deferred lighting needs the complete sky.
struct DiffusePrimaryBatches
{
	std::function<bool(uint32_t)> add_sky;
	std::function<bool()> add_deferred;
	uint32_t samples = 0;
	uint32_t step = 0;
};


struct DiffuseSkyResult
{
	const ITexture* texture = nullptr;
	SharedPrimaryRays primary;
};


class DiffuseSkyPass final
{
public:
	static std::unique_ptr<DiffuseSkyPass> create(IRenderDevice& device, IRayTracing& tracer);

	bool addPasses(GiGraph& gi, DiffusePrimaryBatches& batches);
	void recordSubmission(FenceValue fence);
#ifndef BOREAL_DEPLOY
	void retryFailedPipelines();
#endif
	~DiffuseSkyPass();

private:
	struct SkyHistoryFrame
	{
		uint64_t geometry_version;
		internal::ResourceID environment;
		float sky_intensity;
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
	FenceValue last_use_ = 0;
	bool used_this_frame_ = false;
};

}  // namespace render
