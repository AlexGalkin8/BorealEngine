#pragma once

#include "staticmeshdraw.hpp"

#include <cstdint>
#include <memory>

#include <engine/math/matrix.h>


namespace scene {
class Camera;
struct DirectionalLight;
}  // namespace scene


namespace render {

class FrameTargetResize;
class ICommandList;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;


class DirectionalShadowPass
{
public:
	static std::unique_ptr<DirectionalShadowPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	ITexture& getOutput() const { return *output_; }
	ITexture& getShadowMap() const { return shadow_map_; }

	bool execute(const scene::DirectionalLight& light, const scene::Camera& camera,
		ITexture& depth, const ITexture& world_normal, bool show_shadow_map, const StaticMeshDrawList& draws);

private:
	math::Matrix4x4 buildLightViewProjection(const scene::DirectionalLight& light) const;
	void recordResolve(ICommandList& commands, const scene::Camera& camera, const math::Matrix4x4& light_view_projection,
		const ITexture& depth, const ITexture& world_normal, float depth_bias) const;

	DirectionalShadowPass(IRenderDevice& render_device, IPipelineState& depth_pipeline, IPipelineState& masked_depth_pipeline,
		IPipelineState& resolve_pipeline, ITexture& shadow_map);

private:
	IRenderDevice& render_device_;
	IPipelineState& depth_pipeline_;
	IPipelineState& masked_depth_pipeline_;
	IPipelineState& resolve_pipeline_;
	ITexture& shadow_map_;
	ITexture* output_ = nullptr;
};

}  // namespace render
