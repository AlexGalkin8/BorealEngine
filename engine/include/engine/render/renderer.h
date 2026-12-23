#pragma once

#include <engine/core/utility/utility.h>
#include <engine/render/interface/common.h>
#include <engine/render/rendersettings.h>

#ifndef BOREAL_DEPLOY
#include <engine/math/matrix.h>
#include <engine/render/renderpassstatus.h>
#include <engine/render/passmapresources.h>
#include <engine/render/raytracestats.h>
#include <engine/render/resourcecachestats.h>
#include <optional>
#include <span>
#endif

#include <cstdint>
#include <functional>
#include <memory>
#include <string>


namespace scene {
class Scene;
class Camera;
class StaticMeshActor;
struct CpuAssetCache;
}  // namespace scene

namespace render {
class IRenderDevice;
class ICommandList;
class IPipelineStateManager;
class ITexture;
class IBuffer;
}  // namespace render


namespace render {

enum class EShadingTechnique
{
	kDeferred = 0,
};

enum class ERenderOutput
{
	kBackBuffer,
	kTexture,
};


#ifndef BOREAL_DEPLOY
struct GpuMeshCullingStats
{
	uint32_t total_instances = 0;
	uint32_t visible_instances = 0;
	uint32_t occluded_instances = 0;
};


struct PointLightCullingStats
{
	uint32_t checked_lights = 0;
	uint32_t lights_in_tiles = 0;
};

struct DirectionalShadowVolume
{
	math::Matrix4x4 view_projection;
	float split_far = 0.0f;
};
#endif


class IRenderer : public utility::NonCopyable
{
public:
	template<EShadingTechnique shading_technique>
	static std::unique_ptr<IRenderer> create(IRenderDevice& render_device, const RenderSettings& render_settings);

	// Invoke the recording exactly once and join before returning. Only render-owned data crosses this boundary.
	using RecordFrame = std::function<void()>;
	using FrameExecutor = std::function<void(const RecordFrame&)>;

	virtual void render(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
		ERenderOutput output = ERenderOutput::kBackBuffer, float delta_seconds = 1.0f / 60.0f, const FrameExecutor& execute = {}) = 0;

	const RenderSettings& getRenderSettings() const { return render_settings_; }
	void setDebugView(EDebugRenderView view)
	{
		render_settings_.debug_view = view;
#ifndef BOREAL_DEPLOY
		pass_resource_preview_ = EPassMapResource::kNone;
#endif
	}

	void setLightingModel(ELightingModel model) { render_settings_.lighting_model = model; }
	void setPassSettings(const RenderPassSettings& passes) { render_settings_.passes = passes; }

	// Returns the graphics queue fence, or zero when no model resources need uploading.
	virtual FenceValue prepareSceneResources(const scene::Scene& scene) = 0;
	virtual std::shared_ptr<const scene::CpuAssetCache> snapshotCpuAssets() const = 0;
	virtual bool hasModelResources(const std::string& path) const = 0;
	virtual void setAmbientOcclusion(EAmbientOcclusion implementation) = 0;
	virtual void setTaaImplementation(ETaaImplementation implementation) = 0;
	virtual void invalidateMotionHistory() = 0;
	virtual void invalidateExposureHistory() = 0;
	virtual void resize(uint32_t width, uint32_t height) = 0;
#ifndef BOREAL_DEPLOY
	virtual std::span<const DirectionalShadowVolume> getDirectionalShadowVolumes() const = 0;
	virtual std::optional<GpuMeshCullingStats> getGpuMeshCullingStats() const = 0;
	virtual std::optional<PointLightCullingStats> getPointLightCullingStats() const = 0;
	virtual std::optional<RayTraceStats> getRayTraceStats() const = 0;
	virtual ResourceCacheStats getResourceCacheStats() const = 0;
	virtual std::optional<BvhStats> getBvhStats() const = 0;
	void setRayTraceStatsEnabled(bool enabled, bool sample_traversal = false)
	{
		ray_trace_stats_enabled_ = enabled;
		bvh_traversal_stats_enabled_ = enabled && (bvh_traversal_stats_enabled_ || sample_traversal);
	}
	virtual const RenderPassFrameStatus& getPassFrameStatus() const = 0;
	virtual const PassMapResourceInfos& getPassMapResourceInfos() const = 0;
	virtual const PassMapFrameGraph& getPassMapFrameGraph() const = 0;
	EPassMapResource getPassResourcePreview() const { return pass_resource_preview_; }
	const ITexture* requestGraphThumbnail(const std::string& name)
	{
		thumbnail_request_ = name;
		return thumbnail_ready_ == name ? thumbnail_texture_ : nullptr;
	}

	void setPassResourcePreview(EPassMapResource resource)
	{
		setDebugView(EDebugRenderView::kFinal);
		pass_resource_preview_ = resource;
	}
	virtual ViewportPick renderViewport(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
		const ViewportRenderSettings& settings, float delta_seconds = 1.0f / 60.0f, const FrameExecutor& execute = {}) = 0;
#endif

	virtual ~IRenderer();

protected:
	IRenderer(IRenderDevice& render_device, const RenderSettings& render_settings);

	IRenderDevice& getRenderDevice() { return render_device_; }
	const IRenderDevice& getRenderDevice() const { return render_device_; }

protected:
	RenderSettings render_settings_;
	IRenderDevice& render_device_;
	IPipelineStateManager& pipeline_state_manager_;

#ifndef BOREAL_DEPLOY
	bool ray_trace_stats_enabled_ = false;
	bool bvh_traversal_stats_enabled_ = false;

	std::string thumbnail_request_;
	std::string thumbnail_ready_;
	const ITexture* thumbnail_texture_ = nullptr;
private:
	EPassMapResource pass_resource_preview_ = EPassMapResource::kNone;
#endif
};

}  // namespace render
