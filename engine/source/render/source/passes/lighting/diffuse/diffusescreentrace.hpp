#pragma once

#include "interface/gpuresourcemanager.h"

#include <memory>


namespace scene { class Camera; }

namespace render {

class ICommandList;
class IPipelineState;
class IRenderDevice;

// Classifies generated diffuse rays against the G-buffer before world-space traversal.
class DiffuseScreenTrace final
{
public:
	static std::unique_ptr<DiffuseScreenTrace> create(IRenderDevice& device);
	static float clampDistance(float distance, const ITexture* depth_pyramid);

	void bind(IBuffer& hits) { hits_ = &hits; }
	bool execute(ICommandList& commands, const scene::Camera& camera, const ITexture& depth, const ITexture& geometric_normal,
		const ITexture* depth_pyramid, IBuffer& rays, uint32_t width, uint32_t height, uint32_t ray_count, float max_distance,
		uint32_t first_screen_hit = 0);
	void reproject(ICommandList& commands, const scene::Camera& camera, const ITexture& depth, const ITexture& geometric_normal,
		IBuffer& rays, const IBuffer& hits, const IBuffer& vertices, IBuffer& screen_hits, uint32_t width, uint32_t height,
		uint32_t first_ray, uint32_t ray_count, uint32_t first_screen_hit);
	IBuffer* getHits() const { return hits_; }

private:
	DiffuseScreenTrace(IPipelineState& pipeline, IPipelineState& reproject);

	IPipelineState& pipeline_;
	IPipelineState& reproject_;
	IBuffer* hits_ = nullptr;
};

}  // namespace render
