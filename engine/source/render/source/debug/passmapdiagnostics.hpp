#pragma once

#include <engine/render/passmapresources.h>
#include <engine/render/renderpassstatus.h>


namespace render {

class DeferredLightingPass;
class IGlobalIlluminationPass;
class ITexture;
class PostprocessPass;
enum class ERenderOutput;
struct GpuMeshCullingOutput;
struct LightingPaths;
struct LightingPlan;
struct PointShadowOutput;
struct PostprocessInputs;
struct RenderSettings;

// Borrowed until record() returns. Null outputs denote passes that produced no resource this frame.
struct PassMapFrameInputs
{
	const RenderSettings& settings;
	const LightingPlan& plan;
	const LightingPaths& paths;
	const PostprocessInputs& inputs;
	PostprocessPass& postprocess;
	const DeferredLightingPass& lighting;
	const IGlobalIlluminationPass& ssgi;

	const GpuMeshCullingOutput* gpu_meshes;
	size_t mesh_instance_count;
	bool gpu_culling_available;
	bool use_gpu_culling;
	bool has_translucent_draws;
	bool draw_translucency;
	bool sorted_translucent;
	bool isolated_actor;

	const ITexture* shadow_visibility;
	const PointShadowOutput& point_shadows;
	bool use_point_shadows;
	const ITexture* ambient_visibility;
	bool use_screen_ao;
	bool ao_nrd_active;

	const ITexture& lighting_hdr;
	const ITexture* sky_irradiance;
	const ITexture* sky_radiance;
	const ITexture* software_gi_output;
	bool hybrid_diffuse_active;
	const ITexture* reflection_hits;
	const ITexture* software_specular;
	const ITexture* reflection_output;
	bool early_ssr_ready;
	bool composite_ssr;

	bool sortedOpaque() const;
};

struct PassMapDiagnostics
{
	RenderPassFrameStatus statuses;
	PassMapResourceInfos resources{};
	PassMapFrameGraph graph;

	void record(const PassMapFrameInputs& frame, EPassMapResource preview, ITexture& output_target, ERenderOutput output);
};

}  // namespace render
