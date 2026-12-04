#pragma once

#include "staticmeshdraw.hpp"

#include <cstdint>
#include <memory>

#include <engine/math/matrix.h>
#ifndef BOREAL_DEPLOY
#include <engine/render/renderer.h>
#include <array>
#endif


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
struct ShadowResolveConstants;


inline constexpr uint32_t kDirectionalShadowCascadeCount = 3;

struct DirectionalShadowSamplingConstants
{
	math::Vector4 light_projection_rows[kDirectionalShadowCascadeCount][3];
	math::Vector4 split_depths_and_blend;
	math::Vector4 depth_biases_and_normal_bias;
	float camera_near;
	float camera_far;
	float light_angular_radius_tangent;
};


class DirectionalShadowPass
{
public:
	static std::unique_ptr<DirectionalShadowPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	ITexture& getOutput() const { return *output_; }
	ITexture& getShadowMap() const { return shadow_map_; }
	const DirectionalShadowSamplingConstants& getSamplingConstants() const { return sampling_constants_; }

#ifndef BOREAL_DEPLOY
	std::span<const DirectionalShadowVolume> getVolumes() const { return { volumes_.data(), volume_count_ }; }
#endif

	bool execute(const scene::DirectionalLight& light, const scene::Camera& camera,
		ITexture& depth, const ITexture& world_normal, bool show_shadow_map, const StaticMeshDrawList& draws);

private:
	math::Matrix4x4 buildLightViewProjection(const scene::DirectionalLight& light) const;
	void recordResolve(ICommandList& commands, const ITexture& depth, const ITexture& world_normal, const ShadowResolveConstants& constants) const;

	DirectionalShadowPass(IRenderDevice& render_device, const StaticMeshPipelines& depth_pipelines,
		const StaticMeshPipelines& masked_depth_pipelines, const StaticMeshPipelines& foliage_depth_pipelines,
		IPipelineState& resolve_pipeline, ITexture& shadow_map);

private:
	IRenderDevice& render_device_;
	StaticMeshPipelines depth_pipelines_;
	StaticMeshPipelines masked_depth_pipelines_;
	StaticMeshPipelines foliage_depth_pipelines_;
	IPipelineState& resolve_pipeline_;
	ITexture& shadow_map_;
	DirectionalShadowSamplingConstants sampling_constants_{};
	ITexture* output_ = nullptr;
#ifndef BOREAL_DEPLOY
	std::array<DirectionalShadowVolume, kDirectionalShadowCascadeCount> volumes_;
	size_t volume_count_ = 0;
#endif
};

}  // namespace render
