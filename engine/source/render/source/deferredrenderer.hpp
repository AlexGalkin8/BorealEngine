#pragma once

#ifndef BOREAL_DEPLOY
#include "debug/passmapdiagnostics.hpp"
#include "passes/geometry/editorrendering.hpp"
#endif

#include "deferredpasses.hpp"
#include "frameresources.hpp"
#include "renderer.h"
#include "renderview.hpp"
#include "rendergraph/transientresourcepool.hpp"
#include <memory>
#include <string_view>

namespace scene {
class Scene;
class Camera;
}  // namespace scene

namespace render {
class ICommandList;
struct FrameContext;
class FrameRecording;
struct RenderSceneFrame;
struct RenderSceneInputs;
struct GeometryFrame;
struct LightingResult;
struct PostprocessResult;
class ITexture;
class RenderScene;
}  // namespace render


namespace render {

class DeferredRenderer final : public IRenderer
{
public:
	static std::unique_ptr<DeferredRenderer> create(IRenderDevice& render_device, const RenderSettings& render_settings);

	void render(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target, ERenderOutput output,
		float delta_seconds = 1.0f / 60.0f, const FrameExecutor& execute = {}) override;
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
	const RayTracingSelection& getRayTracingSelection() const override;
	std::optional<RayTraceStats> getRayTraceStats() const override;
	ResourceCacheStats getResourceCacheStats() const override;
	std::optional<BvhStats> getBvhStats() const override;
	const RenderPassFrameStatus& getPassFrameStatus() const override { return pass_map_.statuses; }
	const PassMapResourceInfos& getPassMapResourceInfos() const override { return pass_map_.resources; }
	const PassMapFrameGraph& getPassMapFrameGraph() const override { return pass_map_.graph; }
	ViewportPick renderViewport(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
		const ViewportRenderSettings& settings, float delta_seconds = 1.0f / 60.0f, const FrameExecutor& execute = {}) override;
#endif

	~DeferredRenderer() override;

private:
	DeferredRenderer(IRenderDevice& render_device, const RenderSettings& render_settings);

	void beginFrame();
	void submitFrame(const FrameContext& frame, ITexture& output_target, ERenderOutput output, float delta_seconds);
	bool recordFrame(FrameRecording& recording, const FrameContext& frame, ITexture& output_target,
		ERenderOutput output, float delta_seconds, bool fxaa);
	RenderSceneInputs sceneInputs(const scene::Scene& scene, const RenderViewFrame& view) const;
	FrameContext prepareFrame(RenderViewFrame& view, const RenderSceneFrame& prepared);

#ifndef BOREAL_DEPLOY
	void recordPassMap(const FrameContext& frame, const GeometryFrame& geometry, const LightingResult& lighting,
		const PostprocessResult& postprocess, ITexture& output_target, ICommandList* commands);
#endif

	bool endFrame(const FrameContext& frame);

	bool resizeFrameTargets(uint32_t width, uint32_t height);

private:
	struct FrameIssue
	{
		std::string_view initial;
		std::string_view retry;
		uint32_t width = 0;
		uint32_t height = 0;
		bool retried = false;

		bool operator==(const FrameIssue&) const = default;
	};

	FrameIssue last_issue_;
	FenceValue last_frame_fence_ = 0;
	RenderView render_view_;
	FrameResources resources_;
	DeferredPasses passes_;
	TransientResourcePool transient_pool_;
#ifndef BOREAL_DEPLOY
	EditorRendering editor_;
	PassMapDiagnostics pass_map_;
#endif

	std::unique_ptr<RenderScene> render_scene_;
};

}  // namespace render
