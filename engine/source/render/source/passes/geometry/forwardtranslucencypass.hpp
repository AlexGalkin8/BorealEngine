#pragma once

#include "interface/gpuresourcemanager.h"
#include "interface/commandlist.h"
#include "staticmeshdraw.hpp"

#include <array>
#include <memory>


namespace scene {
class Camera;
struct DirectionalLight;
}  // namespace scene


namespace render {

class IRenderDevice;
class ITexture;
struct DirectionalShadowSamplingConstants;
struct FrameContext;
struct GeometryFrame;
struct LightingResult;


struct ForwardTranslucencyInputs
{
	const ITexture& diffuse_irradiance;
	float diffuse_ibl_intensity;
	ITexture& opaque_depth;
	ITexture& scene_color_hdr;
	ITexture& shadow_atlas;
	const DirectionalShadowSamplingConstants* shadow_constants;
};


class ForwardTranslucencyPass
{
public:
	struct Pipelines
	{
		StaticMeshPipelines mesh;
		IPipelineState* indirect = nullptr;
		IPipelineState* sort = nullptr;
	};

	static bool preparePipelines(IRenderDevice& device, IPipelineStateManager& manager, Pipelines& pipelines);
	static std::unique_ptr<ForwardTranslucencyPass> create(IRenderDevice& device, const Pipelines& pipelines);

	void record(ICommandList& commands, const FrameContext& frame, const GeometryFrame& geometry, const LightingResult& lighting);
	void recordSubmission(FenceValue fence);
#ifndef BOREAL_DEPLOY
	bool scheduledGpuSort() const { return scheduled_gpu_sort_; }
#endif
	~ForwardTranslucencyPass();

private:
	struct ForwardMaterial
	{
		std::array<float, 4> base_color_factor;
		std::array<float, 3> emissive_factor;
		float occlusion_strength;
		uint32_t flags;
		uint32_t first_texture;
		uint32_t double_sided;
	};

	struct IndirectFrame
	{
		UniqueBuffer templates;
		UniqueBuffer materials;
		UniqueBuffer arguments;
		uint64_t geometry_version = UINT64_MAX;
	};

	ForwardTranslucencyPass(IRenderDevice& render_device, const StaticMeshPipelines& pipelines);
	void draw(ICommandList& commands, const StaticMeshDrawList& translucent_draws, const scene::Camera& camera, const scene::DirectionalLight& light,
		const ForwardTranslucencyInputs& inputs, const GpuMeshCullingOutput* culling, uint64_t geometry_version, uint64_t transform_version);
	bool drawGpuSorted(ICommandList& commands, const StaticMeshDrawList& draws, const scene::Camera& camera,
		const ForwardTranslucencyInputs& inputs, const GpuMeshCullingOutput& culling, uint64_t geometry_version);
	void cacheGpuDraws(const ICommandList& commands, const StaticMeshDrawList& draws, uint64_t geometry_version);

private:
	IRenderDevice& render_device_;
#ifndef BOREAL_DEPLOY
	bool scheduled_gpu_sort_ = false;
#endif
	StaticMeshPipelines pipelines_;
	IPipelineState* indirect_pipeline_ = nullptr;
	IPipelineState* sort_pipeline_ = nullptr;
	std::array<IndirectFrame, kBackBufferCount> indirect_frames_{};
	uint64_t cached_geometry_version_ = 0;
	std::vector<IndexedGeometryDraw> draw_templates_;
	std::vector<ForwardMaterial> materials_;
	std::vector<DescriptorResource> material_textures_;
	std::vector<uint32_t> fallback_order_;
	uint64_t fallback_snapshot_version_ = 0;
	math::Vector3 fallback_sort_axis_{};
	std::array<UniqueBuffer, kBackBufferCount> lighting_buffers_{};
	std::array<FenceValue, kBackBufferCount> lighting_fences_{};
	uint32_t lighting_slot_ = 0;
	bool used_this_frame_ = false;
};

}  // namespace render
