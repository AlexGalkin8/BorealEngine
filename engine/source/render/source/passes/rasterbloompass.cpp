#include "bloompass.hpp"


namespace render {

namespace {

class RasterBloomPass final : public IBloomPass
{
public:
	const ITexture& execute(const ITexture& scene_color_hdr) override
	{
		// TODO: Downsample and upsample the bloom mip chain with fullscreen draws.
		return scene_color_hdr;
	}
};

}  // namespace


template<>
std::unique_ptr<IBloomPass> IBloomPass::create<EBloomImplementation::kRaster>()
{
	return std::make_unique<RasterBloomPass>();
}

}  // namespace render
