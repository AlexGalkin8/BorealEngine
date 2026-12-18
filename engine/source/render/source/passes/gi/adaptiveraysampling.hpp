#pragma once

#include "interface/common.h"

#include <memory>


namespace scene { class Camera; }

namespace render {

class IBuffer;
class ICommandList;
class IPipelineState;
class IRenderDevice;
class ITexture;
struct SoftwareGiReceivers;


// Keeps a full-resolution signal while selecting one ray receiver per coherent 2x2 or 4x4 block.
class AdaptiveRaySampling final
{
public:
	static std::unique_ptr<AdaptiveRaySampling> create(IRenderDevice& device, bool specular);
	~AdaptiveRaySampling();
	AdaptiveRaySampling(const AdaptiveRaySampling&) = delete;
	AdaptiveRaySampling& operator=(const AdaptiveRaySampling&) = delete;
	bool prepare(uint32_t width, uint32_t height, FenceValue previous_fence);
	bool classify(ICommandList& commands, const scene::Camera& camera, const ITexture& depth, const ITexture& normal,
		const ITexture& geometric_normal, uint32_t phase, uint32_t max_block_size,
		const SoftwareGiReceivers* specular_receivers = nullptr) const;
	bool mask(ICommandList& commands, IBuffer& rays, uint32_t first_ray, uint32_t ray_count) const;
	bool reconstruct(ICommandList& commands, IBuffer& radiance) const;
	IBuffer& representatives() const { return *representatives_; }

private:
	AdaptiveRaySampling(IRenderDevice& device, IPipelineState& classify, IPipelineState& classify_large,
		IPipelineState& mask, IPipelineState& reconstruct);

private:
	IRenderDevice& device_;
	IPipelineState& classify_;
	IPipelineState& classify_large_;
	IPipelineState& mask_;
	IPipelineState& reconstruct_;
	IBuffer* representatives_ = nullptr;
	uint32_t width_ = 0;
	uint32_t height_ = 0;
};

}  // namespace render
