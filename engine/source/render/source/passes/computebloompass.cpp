#include "bloompass.hpp"


namespace render {

namespace {

class ComputeBloomPass final : public IBloomPass
{
public:
	const ITexture& execute(const ITexture& scene_color_hdr) override
	{
		// TODO: Downsample and upsample the bloom mip chain with compute dispatches.
		return scene_color_hdr;
	}
};

}  // namespace


template<>
std::unique_ptr<IBloomPass> IBloomPass::create<EBloomImplementation::kCompute>()
{
	return std::make_unique<ComputeBloomPass>();
}

}  // namespace render
