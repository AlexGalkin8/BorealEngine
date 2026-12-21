#pragma once

#include <engine/math/vector.h>

#include <cstdint>
#include <memory>


namespace render {

class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
enum class ERenderOutput;


class PassResourcePreview
{
public:
	enum class Mode : uint32_t
	{
		kHdr,
		kDepth,
		kExposure,
		kLdr,
		kEncodedNormal,
	};

	static std::unique_ptr<PassResourcePreview> create(IRenderDevice& device, IPipelineStateManager& pipelines);

	void draw(const ITexture& texture, ITexture& output, ERenderOutput render_output, Mode mode,
		math::Vector2 depth_range, ITexture* depth_write_source) const;

private:
	PassResourcePreview(IRenderDevice& device, IPipelineState& preview_2d, IPipelineState& preview_cube);

	IRenderDevice& render_device_;
	IPipelineState& preview_2d_;
	IPipelineState& preview_cube_;
};

}  // namespace render
