#pragma once

#include "interface/gpuresourcemanager.h"

#include "shadowdrawbatch.hpp"
#include "rendergraph/resourcehandle.hpp"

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

struct FrameGraph;
struct GeometryFrame;
struct ShadowFrame;
struct ShadowInputs;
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

	ITexture& getOutput() const { return *output_; }
	ITexture& getShadowMap() const { return *shadow_map_; }
	const DirectionalShadowSamplingConstants& getSamplingConstants() const { return sampling_constants_; }
	const IBuffer* getReceiverCoverage() const { return receiver_coverage_; }
	bool supportsCascadeCulling() const { return culling_pipeline_ != nullptr; }

#ifndef BOREAL_DEPLOY
	std::span<const DirectionalShadowVolume> getVolumes() const { return { volumes_.data(), volume_count_ }; }
#endif

	bool addPasses(FrameGraph& targets, GraphValueHandle casters, const scene::DirectionalLight& light, const ShadowInputs& inputs,
		const GeometryFrame& geometry, bool preview, bool allow_receiver_culling, const ShadowDrawBatchView& batch, ShadowFrame& result);

private:
	math::Matrix4x4 buildLightViewProjection(const scene::DirectionalLight& light) const;
	const IBuffer* cullCascadeCasters(ICommandList& commands, const std::array<math::Matrix4x4, kDirectionalShadowCascadeCount>& projections,
		const ShadowDrawBatchView& batch, IBuffer& arguments, IBuffer& rows, bool use_receiver_mask, float far_lod_error);
	bool buildReceiverMask(ICommandList& commands, const ShadowReceiverMaskInputs& receivers, IBuffer& receiver_rows) const;
	void recordResolve(ICommandList& commands, const ITexture& depth, const ITexture& world_normal, const ShadowResolveConstants& constants) const;

	DirectionalShadowPass(const ShadowDepthPipelines& depth_pipelines,
		IPipelineState& resolve_pipeline, IPipelineState* culling_pipeline,
		IPipelineState* receiver_mask_pipeline, IPipelineState* translucent_receiver_pipeline);

private:
	ShadowDepthPipelines depth_pipelines_;
	IPipelineState& resolve_pipeline_;
	ITexture* shadow_map_ = nullptr;
	IPipelineState* culling_pipeline_;
	IPipelineState* receiver_mask_pipeline_;
	IPipelineState* translucent_receiver_pipeline_;
	IBuffer* receiver_coverage_ = nullptr;
	DirectionalShadowSamplingConstants sampling_constants_{};
	ITexture* output_ = nullptr;
#ifndef BOREAL_DEPLOY
	std::array<DirectionalShadowVolume, kDirectionalShadowCascadeCount> volumes_;
	size_t volume_count_ = 0;
#endif
};

}  // namespace render
