#pragma once

#include "ambientocclusion/ambientocclusion.hpp"
#include "shadows/shadows.hpp"
#include "lightingplan.hpp"

#include <engine/render/raytracingbackend.h>
#include <engine/render/renderer.h>

#include <memory>


namespace render {

class DeferredLightingPass;
class DirectLighting;
class ICommandList;
class IndirectDiffuse;
class IndirectSpecular;
class ISkyPass;
class RayTracingScene;
struct FrameContext;
struct FrameGraph;
struct GeometryFrame;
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
	RayPairingStatus ray_pairing;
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

	bool addPasses(FrameGraph& graph, const FrameContext& inputs, const GeometryFrame& geometry, std::optional<LightingResult>& result);
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void invalidateHistory();
	void recordSubmission(FenceValue fence);
	bool setAmbientOcclusion(EAmbientOcclusion method);

#ifndef BOREAL_DEPLOY
	std::span<const DirectionalShadowVolume> getDirectionalShadowVolumes() const;
	std::optional<PointLightCullingStats> getPointLightCullingStats() const;
	const RayTracingSelection& getRayTracingSelection() const { return ray_selection_; }
	std::optional<RayTraceStats> getRayTraceStats() const;
	std::optional<BvhStats> getBvhStats() const;
#endif

private:
	struct Frame;
	explicit Lighting(IRenderDevice& device);
	LightingResult finish(Frame& frame);
	SoftwareGiReceivers prepareReceivers(Frame& frame);
	void renderDeferred(ICommandList& commands, const Frame& frame);
	RayTracingScene* getRayTracingScene();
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
	RayTracingSelection ray_selection_;
};

}  // namespace render
