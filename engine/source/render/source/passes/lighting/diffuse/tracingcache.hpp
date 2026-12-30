#pragma once

#include <engine/render/interface/common.h>

#include <cstdint>


namespace render {
class IPipelineState;


// Each table ages independently. A zero fence does not finish the pending frame.
class TracingCacheLifetime
{
public:
	void touch() { used_ = true; }

	FenceValue recordSubmission(FenceValue fence)
	{
		if (!fence) return 0;
		if (used_)
		{
			last_use_ = fence;
			idle_frames_ = 0;
			used_ = false;
		}
		else if (last_use_ && ++idle_frames_ >= kIdleFrames)
		{
			const auto retire = last_use_;
			last_use_ = 0;
			return retire;
		}
		return 0;
	}

private:
	static constexpr uint32_t kIdleFrames = 30;
	FenceValue last_use_ = 0;
	uint32_t idle_frames_ = 0;
	bool used_ = false;
};


struct SkyCachePipelines
{
	IPipelineState* continue_brdf;
	IPipelineState* claim;
	IPipelineState* generate;
	IPipelineState* reduce;
	IPipelineState* reduce_terminal;

	bool supports(bool brdf, bool merged) const
	{
		if (brdf) return continue_brdf != nullptr;
		return claim && generate && (merged ? reduce_terminal : reduce);
	}
};


struct HitCachePipelines
{
	IPipelineState* generate_bounce;
	IPipelineState* generate_cached_brdf;
	IPipelineState* shade;
	IPipelineState* shade_with_bounces;
	IPipelineState* shade_local;

	bool supportsSharing(bool brdf, bool trace_bounces) const
	{
		return (!brdf || generate_cached_brdf) && (trace_bounces ? shade_with_bounces : shade);
	}

	bool supportsLocal(bool brdf, uint32_t rays_per_pixel) const
	{
		return brdf && rays_per_pixel == 1 && generate_cached_brdf && shade_local;
	}
};

}  // namespace render
