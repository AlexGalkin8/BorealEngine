#pragma once

#include "passresourcepreview.hpp"

#include <engine/render/passmapresources.h>
#include <engine/render/renderpassstatus.h>


namespace render {

class DirectLighting;
class DeferredLightingPass;
class IndirectDiffuse;
class ITexture;
struct PostprocessResult;
enum class ERenderOutput;
struct GpuMeshCullingOutput;
struct AmbientOcclusionFrame;
struct IndirectSpecularFrame;
struct LightingPaths;
struct LightingPlan;
struct ShadowFrame;
struct PostprocessInputs;
struct RenderSettings;

// Borrowed until record() returns. Null outputs denote passes that produced no resource this frame.
struct PassMapFrameInputs
{
	const RenderSettings& settings;
	const LightingPlan& plan;
	const LightingPaths& paths;
	const PostprocessInputs& inputs;
	const PostprocessResult& postprocess;
	const DirectLighting& direct_lighting;
	const DeferredLightingPass& lighting;
	const IndirectDiffuse& indirect_diffuse;

	const GpuMeshCullingOutput* gpu_meshes;
	size_t mesh_instance_count;
	bool gpu_culling_available;
	bool use_gpu_culling;
	bool has_translucent_draws;
	bool draw_translucency;
	bool sorted_translucent;
	bool isolated_actor;

	const ShadowFrame& shadows;
	const AmbientOcclusionFrame& ao;

	const ITexture& lighting_hdr;
	const ITexture* sky_irradiance;
	const ITexture* sky_radiance;
	const ITexture* software_gi_output;
	bool hybrid_diffuse_active;
	const IndirectSpecularFrame& specular;

	bool sortedOpaque() const;
};

struct PassMapDiagnostics
{
	RenderPassFrameStatus statuses;
	PassMapResourceInfos resources{};
	PassMapFrameGraph graph;

	bool initialize(IRenderDevice& device, IPipelineStateManager& pipelines);
	void record(const PassMapFrameInputs& frame, EPassMapResource preview, ITexture& output_target, ERenderOutput output);

private:
	std::unique_ptr<PassResourcePreview> preview_;
};

}  // namespace render
