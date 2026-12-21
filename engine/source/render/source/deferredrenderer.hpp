#pragma once

#ifndef BOREAL_DEPLOY
#include "debug/passmapdiagnostics.hpp"
#include "passes/geometry/editorrendering.hpp"
#endif

#include "deferredpasses.hpp"
#include "frameresources.hpp"
#include "renderer.h"
#include "renderview.hpp"
#include <memory>

namespace scene {
class Scene;
class Camera;
}  // namespace scene

namespace render {
struct FrameContext;
struct GeometryFrame;
struct LightingResult;
class ITexture;
class RenderScene;
}  // namespace render


namespace render {

class DeferredRenderer final : public IRenderer
{
public:
	static std::unique_ptr<DeferredRenderer> create(IRenderDevice& render_device, const RenderSettings& render_settings);

	void render(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target, ERenderOutput output,
		float delta_seconds = 1.0f / 60.0f) override;
	FenceValue prepareSceneResources(const scene::Scene& scene) override;
	std::shared_ptr<const scene::CpuAssetCache> snapshotCpuAssets() const override;
	bool hasModelResources(const std::string& path) const override;
	void setAmbientOcclusion(EAmbientOcclusion implementation) override;
	void setTaaImplementation(ETaaImplementation implementation) override;
	void invalidateMotionHistory() override;
	void invalidateExposureHistory() override;
	void resize(uint32_t width, uint32_t height) override;
#ifndef BOREAL_DEPLOY
	std::span<const DirectionalShadowVolume> getDirectionalShadowVolumes() const override;
	std::optional<GpuMeshCullingStats> getGpuMeshCullingStats() const override;
	std::optional<PointLightCullingStats> getPointLightCullingStats() const override;
	std::optional<RayTraceStats> getRayTraceStats() const override;
	ResourceCacheStats getResourceCacheStats() const override;
	std::optional<BvhStats> getBvhStats() const override;
	const RenderPassFrameStatus& getPassFrameStatus() const override { return pass_map_.statuses; }
	const PassMapResourceInfos& getPassMapResourceInfos() const override { return pass_map_.resources; }
	const PassMapFrameGraph& getPassMapFrameGraph() const override { return pass_map_.graph; }
	ViewportPick renderViewport(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
		const ViewportRenderSettings& settings, float delta_seconds = 1.0f / 60.0f) override;
#endif

	~DeferredRenderer() override;

private:
	DeferredRenderer(IRenderDevice& render_device, const RenderSettings& render_settings);

	void renderTranslucency(const FrameContext& frame, const GeometryFrame& geometry, const LightingResult& lighting);
	void renderPostprocess(const FrameContext& frame, const GeometryFrame& geometry, const LightingResult& lighting,
		ITexture& output_target, ERenderOutput output, float delta_seconds);
	void endFrame(const FrameContext& frame);

	bool resizeFrameTargets(uint32_t width, uint32_t height);
	void waitForLastFrame();

private:
	FenceValue last_frame_fence_ = 0;
	RenderView render_view_;
	FrameResources resources_;
	DeferredPasses passes_;
#ifndef BOREAL_DEPLOY
	EditorRendering editor_;
	PassMapDiagnostics pass_map_;
#endif

	std::unique_ptr<RenderScene> render_scene_;
};

}  // namespace render
