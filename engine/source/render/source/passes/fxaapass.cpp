#include "antialiasingpass.hpp"


namespace render {

namespace {

class FxaaPass final : public IAntiAliasingPass
{
public:
	EAntiAliasingStage getStage() const override { return EAntiAliasingStage::kAfterToneMapping; }

	const ITexture& execute(const ITexture& color) override
	{
		// TODO: Resolve edges from the tone-mapped color into a separate output texture.
		return color;
	}
};

}  // namespace


template<>
std::unique_ptr<IAntiAliasingPass> IAntiAliasingPass::create<EAntiAliasingMethod::kFxaa>()
{
	return std::make_unique<FxaaPass>();
}

}  // namespace render
