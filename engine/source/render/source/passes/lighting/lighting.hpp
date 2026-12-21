#pragma once

#include "ambientocclusion/ambientocclusion.hpp"
#include "shadows/shadows.hpp"
#include "lightingplan.hpp"

#include <engine/render/renderer.h>

#include <memory>


namespace render {

class DeferredLightingPass;
class DirectLighting;
class IndirectDiffuse;
class IndirectSpecular;
class ISkyPass;
class RayTracingScene;
struct FrameContext;
struct SoftwareGiReceivers;


#ifndef BOREAL_DEPLOY
struct LightingDiagnostics
{
	const DirectLighting& direct_lighting;
	const DeferredLightingPass& deferred;
	const IndirectDiffuse& indirect_diffuse;
	const ITexture& lighting_hdr;
	const ITexture* sky_irradiance;
	const ITexture* sky_radiance;
	const ITexture* software_gi_output;
	bool hybrid_diffuse_active;
	const ITexture* reflection_hits;
	const ITexture* software_specular;
	const ITexture* reflection_composite;
	bool early_ssr;
	bool composite_ssr;
};
#endif


// Borrowed textures remain valid through translucency, postprocessing and Pass Map.
struct LightingResult
{
	ITexture& scene_color;
	const ITexture& postprocess_color;
	const ITexture& reflection_preview;
	LightingPlan plan;
	LightingPaths paths;
	ShadowFrame shadows;
	AmbientOcclusionFrame ao;
	bool draw_translucency;
#ifndef BOREAL_DEPLOY
	LightingDiagnostics debug;
#endif
};


class Lighting final
{
public:
	static std::unique_ptr<Lighting> create(IRenderDevice& device, IPipelineStateManager& pipelines, const RenderSettings& settings);
	~Lighting();

	LightingResult execute(const FrameContext& inputs, const GpuMeshCullingOutput* gpu_meshes);
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void invalidateHistory();
	void recordSubmission(FenceValue fence);
	bool setAmbientOcclusion(EAmbientOcclusion method, uint32_t width, uint32_t height);

#ifndef BOREAL_DEPLOY
	std::span<const DirectionalShadowVolume> getDirectionalShadowVolumes() const;
	std::optional<PointLightCullingStats> getPointLightCullingStats() const;
	std::optional<RayTraceStats> getRayTraceStats() const;
	std::optional<BvhStats> getBvhStats() const;
#endif

private:
	struct Frame;
	explicit Lighting(IRenderDevice& device);
	void prepare(Frame& frame);
	void renderShadows(Frame& frame, const GpuMeshCullingOutput* gpu_meshes);
	SoftwareGiReceivers prepareReceivers(Frame& frame);
	void renderDeferred(const Frame& frame);
	void renderSky(Frame& frame);
	ITexture& renderReflections(Frame& frame, const SoftwareGiReceivers& receivers);
	RayTracingScene* getRayTracingScene(const FrameContext& inputs);
	void configureTracing(const FrameContext& inputs);

	IRenderDevice& device_;
	std::unique_ptr<Shadows> shadows_;
	std::unique_ptr<AmbientOcclusion> ao_;
	std::unique_ptr<RayTracingScene> ray_scene_;
	std::unique_ptr<IndirectDiffuse> diffuse_;
	std::unique_ptr<DirectLighting> direct_;
	std::unique_ptr<DeferredLightingPass> deferred_;
	std::unique_ptr<ISkyPass> sky_;
	std::unique_ptr<IndirectSpecular> specular_;
	bool ray_scene_initialized_ = false;
#ifndef BOREAL_DEPLOY
	uint64_t trace_frame_ = 0;
#endif
};

}  // namespace render
