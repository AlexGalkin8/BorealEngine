#pragma once

#include <memory>


namespace scene { class Camera; }


namespace render {
struct FrameGraph;
struct GBufferTargets;
class ICommandList;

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
	bool early_ssr = false;
	bool composite_ssr = false;
};


class IndirectSpecular final
{
public:
	static std::unique_ptr<IndirectSpecular> create(IRenderDevice& device, IPipelineStateManager& pipelines);
	~IndirectSpecular();

	void declareTargets(FrameGraph& targets, bool trace, bool composite) const;
	void traceScreen(ICommandList& commands, IndirectSpecularFrame& frame, const GBufferTargets& gbuffer, const ITexture* depth_pyramid) const;
	void preparePrimary(IndirectSpecularFrame& frame, SoftwareGiReceivers& receivers, const ITexture* depth_pyramid) const;
	void composite(ICommandList& commands, IndirectSpecularFrame& frame, const ITexture& specular_ibl, const ITexture& specular_response) const;

private:
	explicit IndirectSpecular(std::unique_ptr<ScreenSpaceReflectionsPass> screen);

	std::unique_ptr<ScreenSpaceReflectionsPass> screen_;
};

}  // namespace render
