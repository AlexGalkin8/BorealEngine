#pragma once

#include "directionalshadowpass.hpp"
#include "pointshadowpass.hpp"

#include <memory>
#include <vector>


namespace render {

struct ShadowInputs
{
	const scene::Scene& scene;
	const scene::Camera& camera;
	ITexture& depth;
	const ITexture& normal;
	const StaticMeshDrawList& opaque;
	size_t mesh_count;
	uint64_t mesh_version;
	const GpuMeshCullingOutput* gpu_meshes;
	uint32_t translucent_count;
};


struct ShadowFrame
{
	const DirectionalShadowPass* sun = nullptr;
	ITexture* preview = nullptr;
	PointShadowOutput points{};
	bool use_point_shadows = false;

	ITexture* visibility() const { return sun ? &sun->getOutput() : nullptr; }
	ITexture& visibilityOr(ITexture& white) const { return sun ? sun->getOutput() : white; }
	ITexture& atlasOr(ITexture& white) const { return sun ? sun->getShadowMap() : white; }
	const DirectionalShadowSamplingConstants* sampling() const { return sun ? &sun->getSamplingConstants() : nullptr; }
};


class Shadows final
{
public:
	static std::unique_ptr<Shadows> create(IRenderDevice& device, IPipelineStateManager& pipelines);

	ShadowFrame execute(const ShadowInputs& inputs, const RenderPassSettings& passes, EDebugRenderView view);
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void recordSubmission(FenceValue fence);

#ifndef BOREAL_DEPLOY
	std::span<const DirectionalShadowVolume> getVolumes() const { return directional_->getVolumes(); }
#endif

private:
	Shadows(IRenderDevice& device, std::unique_ptr<DirectionalShadowPass> directional, std::unique_ptr<PointShadowPass> point);

	ShadowDrawBatch draws_;
	std::unique_ptr<DirectionalShadowPass> directional_;
	std::unique_ptr<PointShadowPass> point_;
	std::vector<uint32_t> point_order_;
};

}  // namespace render
