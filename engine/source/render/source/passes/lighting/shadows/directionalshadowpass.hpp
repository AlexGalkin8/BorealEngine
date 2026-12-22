#pragma once

#include "interface/gpuresourcemanager.h"

#include "shadowdrawbatch.hpp"

#include <array>
#include <cstdint>
#include <memory>

#include <engine/math/matrix.h>
#ifndef BOREAL_DEPLOY
#include <engine/render/renderer.h>
#endif


namespace scene {
class Camera;
struct DirectionalLight;
}  // namespace scene


namespace render {

class FrameTargetResize;
class IBuffer;
class ICommandList;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
struct ShadowResolveConstants;
struct ShadowReceiverMaskInputs;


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


struct TranslucentShadowReceivers
{
	const IBuffer* instances = nullptr;
	uint32_t begin = 0;
	uint32_t count = 0;
};


class DirectionalShadowPass
{
public:
	static std::unique_ptr<DirectionalShadowPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	ITexture& getOutput() const { return *output_; }
	ITexture& getShadowMap() const { return *shadow_map_; }
	const DirectionalShadowSamplingConstants& getSamplingConstants() const { return sampling_constants_; }
	const IBuffer* getReceiverCoverage() const { return receiver_coverage_; }
	bool supportsCascadeCulling() const { return culling_pipeline_ != nullptr; }

#ifndef BOREAL_DEPLOY
	std::span<const DirectionalShadowVolume> getVolumes() const { return { volumes_.data(), volume_count_ }; }
#endif

	bool execute(const scene::DirectionalLight& light, const scene::Camera& camera,
		ITexture& depth, const ITexture& world_normal, bool show_shadow_map, bool allow_receiver_culling,
		const StaticMeshDrawList& draws, const ShadowDrawBatchView& batch, const TranslucentShadowReceivers& translucent);
	void recordSubmission(FenceValue fence);
	~DirectionalShadowPass();

private:
	struct CullingFrame
	{
		UniqueBuffer arguments;
		UniqueBuffer receiver_rows;
		FenceValue fence = 0;
	};

private:
	math::Matrix4x4 buildLightViewProjection(const scene::DirectionalLight& light) const;
	const IBuffer* prepareCascadeDraws(ICommandList& commands, const std::array<math::Matrix4x4, kDirectionalShadowCascadeCount>& projections,
		const ShadowDrawBatchView& batch, const ShadowReceiverMaskInputs* receivers, float far_lod_error);
	const IBuffer* cullCascadeCasters(ICommandList& commands, const std::array<math::Matrix4x4, kDirectionalShadowCascadeCount>& projections,
		const ShadowDrawBatchView& batch, CullingFrame& frame, bool use_receiver_mask, float far_lod_error);
	bool buildReceiverMask(ICommandList& commands, const ShadowReceiverMaskInputs& receivers, IBuffer& receiver_rows) const;
	void recordResolve(ICommandList& commands, const ITexture& depth, const ITexture& world_normal, const ShadowResolveConstants& constants) const;

	DirectionalShadowPass(IRenderDevice& render_device, const ShadowDepthPipelines& depth_pipelines,
		IPipelineState& resolve_pipeline, UniqueTexture shadow_map, IPipelineState* culling_pipeline,
		IPipelineState* receiver_mask_pipeline, IPipelineState* translucent_receiver_pipeline);

private:
	IRenderDevice& render_device_;
	ShadowDepthPipelines depth_pipelines_;
	IPipelineState& resolve_pipeline_;
	UniqueTexture shadow_map_;
	IPipelineState* culling_pipeline_;
	IPipelineState* receiver_mask_pipeline_;
	IPipelineState* translucent_receiver_pipeline_;
	std::array<CullingFrame, 3> culling_frames_{};
	CullingFrame* active_culling_frame_ = nullptr;
	IBuffer* receiver_coverage_ = nullptr;
	DirectionalShadowSamplingConstants sampling_constants_{};
	UniqueTexture output_;
#ifndef BOREAL_DEPLOY
	std::array<DirectionalShadowVolume, kDirectionalShadowCascadeCount> volumes_;
	size_t volume_count_ = 0;
#endif
};

}  // namespace render
