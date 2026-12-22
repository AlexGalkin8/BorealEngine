#pragma once

#include <memory>


namespace scene { class Camera; }


namespace render {

class FrameTargetResize;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
class ScreenSpaceReflectionsPass;
class SoftwareGiPass;
struct LightingPaths;
struct LightingPlan;
struct RenderPassSettings;
struct SharedPrimaryRays;
struct SoftwareGiLights;
struct SoftwareGiReceivers;
struct SoftwareGiSky;


struct IndirectSpecularFrame
{
	const scene::Camera& camera;
	const RenderPassSettings& passes;
	const LightingPlan& plan;
	const LightingPaths& paths;
	ITexture& lighting;
	const ITexture* depth_pyramid = nullptr;
	const ITexture* hits = nullptr;
	const ITexture* software_output = nullptr;
	ITexture* composite_output = nullptr;
	bool targets_ready = false;
	bool early_ssr = false;
	bool composite_ssr = false;
};


// Borrow the shared tracer and the specular range after diffuse has prepared paired shadows.
struct SpecularTraceInputs
{
	SoftwareGiPass* software;
	const SoftwareGiLights& lights;
	const SoftwareGiSky& environment;
	const SharedPrimaryRays& primary;
};


class IndirectSpecular final
{
public:
	static std::unique_ptr<IndirectSpecular> create(IRenderDevice& device, IPipelineStateManager& pipelines);
	~IndirectSpecular();

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void preparePrimary(IndirectSpecularFrame& frame, SoftwareGiReceivers& receivers, const ITexture* depth_pyramid) const;
	ITexture& resolve(IndirectSpecularFrame& frame, const SoftwareGiReceivers& receivers, const SpecularTraceInputs& trace,
		const ITexture& specular_ibl, const ITexture& specular_response) const;

private:
	explicit IndirectSpecular(std::unique_ptr<ScreenSpaceReflectionsPass> screen);
	const ITexture* traceScreen(const IndirectSpecularFrame& frame, const SoftwareGiReceivers& receivers) const;

	std::unique_ptr<ScreenSpaceReflectionsPass> screen_;
};

}  // namespace render
