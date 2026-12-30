#pragma once

#include "passes/lighting/lightingplan.hpp"
#include "diffuseskypass.hpp"
#include "raytracedgi.hpp"

#include "rendergraph/framegraph.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>


namespace render {

struct FrameLights;

class FrameTargetResize;
class IGlobalIlluminationPass;


// Frame-local inputs and shared rays survive both sides of deferred lighting.
struct IndirectDiffuseFrame
{
	const scene::Camera& camera;
	const RenderPassSettings& passes;
	const LightingPlan& plan;
	const MeshMotionFrame& motion;
	std::span<const StaticMeshDraw> draws{};
	uint64_t geometry_version = 0;
	uint64_t mesh_snapshot = 0;
	SoftwareGiLights lights{};
	SoftwareGiSky sky{};
	SoftwareGiSky environment{};
	PairedPrimaryRays paired{};
	ShadowPairingPlan shadow_pairing{};
#ifndef BOREAL_DEPLOY
	bool primary_pair_recorded = false;
#endif
	DiffuseSkyResult sky_result{};
	const ITexture* screen_output = nullptr;
	const ITexture* software_output = nullptr;

	void setLights(const FrameLights& sources, const ITexture* radiance);
	bool needsDiffuse() const;
	bool needsSoftwareScene() const;
};


// Handles are fixed at declaration. Scene readiness and successful ray ranges
// are populated by scheduled producers and never change the allocation plan.
struct GiGraph
{
	FrameGraph& targets;
	IndirectDiffuseFrame& frame;
	LightingPaths requested;
	LightingPaths& paths;
	std::optional<SoftwareGiReceivers>& receivers;
	GraphValueHandle ready;
	GraphValueHandle scene_ready;
	RayTracingScene* scene;
	bool sky_ready = false;
	std::optional<GraphTextureHandle> sky;
	std::optional<GraphTextureHandle> diffuse;
	std::optional<GraphTextureHandle> specular;
	std::optional<GraphTextureHandle> screen;
	std::optional<GraphBufferHandle> rays;
	std::optional<GraphBufferHandle> hits;
	std::optional<PrimaryScratch> diffuse_scratch;
	std::optional<PrimaryScratch> specular_scratch;
	std::vector<GraphBufferHandle> diffuse_buffers;
	std::vector<GraphBufferHandle> specular_buffers;
	const ITexture* specular_result = nullptr;
	// Both paths must declare compatible shaders before diffuse execution can publish hit lighting.
	bool share_hit_lighting = false;

	SharedPrimaryRays& primary()
	{
		return frame.sky_result.primary ? frame.sky_result.primary : frame.paired.diffuse;
	}

	void readReceivers(RenderGraphBuilder& builder) const
	{
		builder.read(ready);
		targets.readGeometry(builder);
		if (targets.screen_pyramid) builder.read(*targets.screen_pyramid);
		if (targets.reflection_hits && requested.hybrid_specular) builder.read(*targets.reflection_hits);
	}
};


class IndirectDiffuse final
{
public:
	static std::unique_ptr<IndirectDiffuse> create(IRenderDevice& device, IPipelineStateManager& pipelines);
	~IndirectDiffuse();

	void initialize(GiGraph& gi, const ITexture& white);
	LightingPaths prepare(GiGraph& gi, const ITexture& lighting);
	bool addPasses(GiGraph& gi, ELightingModel model, const std::function<bool()>& add_deferred);

	const ITexture& screenOutput(bool raw) const;
	const ITexture& debugOutput(const IndirectDiffuseFrame& frame, const ITexture& fallback) const;
	bool usedScreenTrace() const;
	SoftwareGiPass* sharedSoftwarePass() const { return software_.get(); }

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void invalidateHistory();
	void recordSubmission(FenceValue fence);

private:
	IndirectDiffuse(IRenderDevice& device, IPipelineStateManager& pipelines, std::unique_ptr<IGlobalIlluminationPass> screen);

	IRenderDevice& device_;
	IPipelineStateManager& pipelines_;
	std::unique_ptr<IGlobalIlluminationPass> screen_;
	std::unique_ptr<DiffuseSkyPass> sky_;
	std::unique_ptr<SoftwareGiPass> software_;
	std::optional<std::pair<uint32_t, uint32_t>> failed_ssgi_size_;
#ifndef BOREAL_DEPLOY
	uint64_t shader_reload_revision_ = 0;
#endif
	bool software_initialized_ = false;
	bool sky_initialized_ = false;
	bool sky_fallback_reported_ = false;
};

}  // namespace render
