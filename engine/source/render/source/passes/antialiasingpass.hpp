#pragma once

#include <memory>


namespace render {

class ITexture;


enum class EAntiAliasingMethod
{
	kFxaa,
};


enum class EAntiAliasingStage
{
	kAfterToneMapping,
};


class IAntiAliasingPass
{
public:
	template<EAntiAliasingMethod method>
	static std::unique_ptr<IAntiAliasingPass> create() = delete;

	virtual ~IAntiAliasingPass() = default;

	virtual EAntiAliasingStage getStage() const = 0;

	// The input and returned texture must remain valid for the rest of the frame.
	virtual const ITexture& execute(const ITexture& color) = 0;
};


template<>
std::unique_ptr<IAntiAliasingPass> IAntiAliasingPass::create<EAntiAliasingMethod::kFxaa>();

}  // namespace render
