#pragma once

#include <memory>


namespace render {

class ITexture;


enum class EBloomImplementation
{
	kRaster,
	kCompute,
};


class IBloomPass
{
public:
	template<EBloomImplementation implementation>
	static std::unique_ptr<IBloomPass> create() = delete;

	virtual ~IBloomPass() = default;

	// Returns HDR scene color with bloom composited before tone mapping.
	virtual const ITexture& execute(const ITexture& scene_color_hdr) = 0;
};


template<>
std::unique_ptr<IBloomPass> IBloomPass::create<EBloomImplementation::kRaster>();

template<>
std::unique_ptr<IBloomPass> IBloomPass::create<EBloomImplementation::kCompute>();

}  // namespace render
