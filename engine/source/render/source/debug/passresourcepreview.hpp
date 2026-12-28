#pragma once

#include "../../../../shaders/shared/debug_views.hlsli"

#include <engine/math/vector.h>

#include <cstdint>
#include <memory>


namespace render {

class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
class ICommandList;


class PassResourcePreview
{
public:
	using Mode = EPassPreviewMode;

	static std::unique_ptr<PassResourcePreview> create(IRenderDevice& device, IPipelineStateManager& pipelines);

	void draw(ICommandList& commands, const ITexture& texture, ITexture& output, Mode mode,
		math::Vector2 depth_range, const ITexture* base_color = nullptr) const;

private:
	PassResourcePreview(IRenderDevice& device, IPipelineState& preview_2d, IPipelineState& preview_cube);

	IRenderDevice& render_device_;
	IPipelineState& preview_2d_;
	IPipelineState& preview_cube_;
	IPipelineState* pixel_2d_ = nullptr;
	IPipelineState* pixel_cube_ = nullptr;
};

}  // namespace render
