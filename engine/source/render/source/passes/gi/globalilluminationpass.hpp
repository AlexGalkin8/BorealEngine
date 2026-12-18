#pragma once

#include <engine/math/matrix.h>

#include <cstdint>
#include <span>


namespace scene {
class Camera;
}  // namespace scene


namespace render {
enum class ELightingModel : uint32_t;
class FrameTargetResize;
class ITexture;
struct RenderPassSettings;


struct GlobalIlluminationInputs
{
	ITexture& depth;
	const ITexture& world_normal;
	const ITexture& source_lighting;
	const ITexture& base_color;
	const ITexture& material;
	const ITexture& geometric_normal;
	const ITexture& emissive;
	const ITexture& specular;
	const ITexture& motion_vectors;
	const ITexture* rsm_source_lighting;
	std::span<const uint32_t> rsm_light_indices;
	const ITexture* depth_pyramid = nullptr;
};


class IGlobalIlluminationPass
{
public:
	virtual ~IGlobalIlluminationPass() = default;

	virtual const ITexture& getOutput(bool raw) const = 0;
	virtual void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) = 0;
	virtual void allocateHybridTargets(uint32_t width, uint32_t height, FrameTargetResize& targets) = 0;
	virtual void invalidateHistory() = 0;
	virtual void execute(const scene::Camera& camera, const GlobalIlluminationInputs& inputs, const math::Matrix4x4& previous_view_projection,
		const RenderPassSettings& passes, ELightingModel lighting_model) = 0;
	virtual void clearOutput(bool raw) const = 0;
	virtual void composite(ITexture& lighting_target, const ITexture* rsm_lighting, const ITexture* rsm_source_lighting,
		bool indirect_only) const = 0;
};

}  // namespace render
