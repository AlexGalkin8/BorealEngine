#include "fogpass.hpp"


namespace render {

namespace {

class ExponentialHeightFogPass final : public IFogPass
{
public:
	ITexture& execute(const FogInputs& inputs) override
	{
		// TODO: Integrate the exponential density profile from the camera to the opaque surface.
		return inputs.scene_color_hdr;
	}
};

}  // namespace


template<>
std::unique_ptr<IFogPass> IFogPass::create<EFogImplementation::kExponentialHeight>()
{
	return std::make_unique<ExponentialHeightFogPass>();
}

}  // namespace render
