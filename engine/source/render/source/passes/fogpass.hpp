#pragma once

#include <memory>


namespace scene {
class Camera;
struct DirectionalLight;
struct FogSettings;
}  // namespace scene


namespace render {

class ITexture;


enum class EFogImplementation
{
	kExponentialHeight,
	kVolumetric,
};


struct FogInputs
{
	const scene::Camera& camera;
	const scene::DirectionalLight& directional_light;
	const scene::FogSettings& fog;
	const ITexture& opaque_depth;
	ITexture& scene_color_hdr;
};


class IFogPass
{
public:
	template<EFogImplementation implementation>
	static std::unique_ptr<IFogPass> create() = delete;

	virtual ~IFogPass() = default;

	// Returns opaque HDR scene color with fog composited.
	virtual ITexture& execute(const FogInputs& inputs) = 0;
};


template<>
std::unique_ptr<IFogPass> IFogPass::create<EFogImplementation::kExponentialHeight>();

template<>
std::unique_ptr<IFogPass> IFogPass::create<EFogImplementation::kVolumetric>();

}  // namespace render
