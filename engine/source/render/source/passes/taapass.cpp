#include "antialiasingpass.hpp"


namespace render {

namespace {

class TaaPass final : public IAntiAliasingPass
{
public:
	EAntiAliasingStage getStage() const override { return EAntiAliasingStage::kBeforeToneMapping; }

	const ITexture& execute(const ITexture& color) override
	{
		// TODO: Add jitter, motion vectors and depth before resolving HDR color against history.
		return color;
	}
};

}  // namespace


template<>
std::unique_ptr<IAntiAliasingPass> IAntiAliasingPass::create<EAntiAliasingMethod::kTaa>()
{
	return std::make_unique<TaaPass>();
}

}  // namespace render
