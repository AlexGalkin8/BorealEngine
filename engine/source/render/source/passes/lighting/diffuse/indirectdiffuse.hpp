#pragma once

#include "passes/lighting/lightingplan.hpp"
#include "diffuseskypass.hpp"
#include "softwaregipass.hpp"

#include <memory>
#include <span>


namespace scene { class Scene; }


namespace render {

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
	DiffuseSkyResult sky_result{};
	const ITexture* screen_output = nullptr;
	const ITexture* software_output = nullptr;

	void setLights(const scene::Scene& scene, const ITexture* radiance);
	bool needsDiffuse() const;
	bool needsSoftwareScene() const;
};


class IndirectDiffuse final
{
public:
	static std::unique_ptr<IndirectDiffuse> create(IRenderDevice& device, IPipelineStateManager& pipelines);
	~IndirectDiffuse();

	LightingPaths prepare(IndirectDiffuseFrame& frame, RayTracingScene* scene, const ITexture& white, const ITexture& lighting);
	void preparePrimary(IndirectDiffuseFrame& frame, const LightingPaths& paths, const SoftwareGiReceivers& receivers, RayTracingScene* scene);
	void resolve(IndirectDiffuseFrame& frame, const LightingPaths& paths, const SoftwareGiReceivers& receivers,
		const ITexture& screen_source, ITexture& lighting, ELightingModel model);

	const ITexture& screenOutput(bool raw) const;
	const ITexture& debugOutput(const IndirectDiffuseFrame& frame, const ITexture& fallback) const;
	bool usedScreenTrace() const;
	SoftwareGiPass* sharedSoftwarePass() const { return software_.get(); }

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void invalidateHistory();
	void recordSubmission(FenceValue fence);

private:
	IndirectDiffuse(IRenderDevice& device, IPipelineStateManager& pipelines, std::unique_ptr<IGlobalIlluminationPass> screen);
	void traceSky(IndirectDiffuseFrame& frame, const LightingPaths& paths, const SoftwareGiReceivers& receivers, RayTracingScene* scene);

	IRenderDevice& device_;
	IPipelineStateManager& pipelines_;
	std::unique_ptr<IGlobalIlluminationPass> screen_;
	std::unique_ptr<DiffuseSkyPass> sky_;
	std::unique_ptr<SoftwareGiPass> software_;
	bool software_initialized_ = false;
	bool sky_initialized_ = false;
	bool sky_fallback_reported_ = false;
};

}  // namespace render
