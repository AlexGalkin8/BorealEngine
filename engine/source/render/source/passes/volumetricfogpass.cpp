#include "fogpass.hpp"


namespace render {

namespace {

class VolumetricFogPass final : public IFogPass
{
public:
	ITexture& execute(const FogInputs& inputs) override
	{
		integrateDirectionalScattering(inputs);
		return inputs.scene_color_hdr;
	}

private:
	void integrateDirectionalScattering(const FogInputs&)
	{
		// TODO: Sample directional shadow visibility in the fog volume and integrate in-scattering and transmittance.
	}
};

}  // namespace


template<>
std::unique_ptr<IFogPass> IFogPass::create<EFogImplementation::kVolumetric>()
{
	return std::make_unique<VolumetricFogPass>();
}

}  // namespace render
