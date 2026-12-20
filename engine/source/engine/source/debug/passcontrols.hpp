#pragma once

#include <engine/render/renderer.h>


namespace engine {

using render::RenderPassSettings;

struct PassControls
{
	const char* name;
	bool RenderPassSettings::* enabled;
	render::ERenderPass pass;
#ifdef BOREAL_PROFILING
	const char* gpu_path = nullptr;
#endif
};

#ifdef BOREAL_PROFILING
#define PASS_TIMING_PATH(name) , "/Deferred renderer/" name
#else
#define PASS_TIMING_PATH(name)
#endif

using Pass = render::ERenderPass;
inline constexpr PassControls kPasses[] = {
	{ "GPU mesh culling", &RenderPassSettings::gpu_mesh_culling, Pass::kGpuMeshCulling PASS_TIMING_PATH("GPU mesh culling/Frustum culling") },
	{ "GPU sorting", &RenderPassSettings::gpu_sorting, Pass::kGpuSorting PASS_TIMING_PATH("GPU mesh culling/Sort opaque instances by depth") },
	{ "Depth prepass", &RenderPassSettings::depth_prepass, Pass::kDepthPrepass PASS_TIMING_PATH("Depth prepass") },
	{ "G-buffer", &RenderPassSettings::gbuffer, Pass::kGBuffer PASS_TIMING_PATH("G-buffer") },
	{ "Directional shadows", &RenderPassSettings::directional_shadows, Pass::kDirectionalShadows PASS_TIMING_PATH("DirectionalShadow") },
	{ "Point shadows", &RenderPassSettings::point_shadows, Pass::kPointShadows PASS_TIMING_PATH("PointShadow") },
	{ "Ambient Occlusion", &RenderPassSettings::ambient_occlusion, Pass::kSsao PASS_TIMING_PATH("Raster SSAO") },
	{ "Point light culling", &RenderPassSettings::tiled_point_lights, Pass::kPointLightCulling PASS_TIMING_PATH("Point light culling") },
	{ "Deferred lighting", &RenderPassSettings::deferred_lighting, Pass::kDeferredLighting PASS_TIMING_PATH("DeferredLighting") },
	{ "Indirect Diffuse", &RenderPassSettings::global_illumination, Pass::kGlobalIllumination },
	{ "SSGI", &RenderPassSettings::screen_space_global_illumination, Pass::kSsgi },
	{ "Software GI", &RenderPassSettings::software_gi, Pass::kSoftwareGi },
	{ "Sky", &RenderPassSettings::sky, Pass::kSky PASS_TIMING_PATH("Sky") },
	{ "Screen-space reflections", &RenderPassSettings::screen_space_reflections, Pass::kSsr PASS_TIMING_PATH("Screen-space reflections") },
	{ "Indirect Specular", &RenderPassSettings::software_specular_reflections, Pass::kSoftwareSpecular
		PASS_TIMING_PATH("Indirect Specular") },
	{ "Reflection composite", nullptr, Pass::kReflectionComposite PASS_TIMING_PATH("Reflection composite") },
	{ "Forward translucency", &RenderPassSettings::forward_translucency, Pass::kForwardTranslucency
		PASS_TIMING_PATH("Forward translucency/Raster translucency") },
	{ "Postprocess", &RenderPassSettings::postprocess, Pass::kPostprocess PASS_TIMING_PATH("Postprocess") },
	{ "TAA", &RenderPassSettings::taa, Pass::kTaa PASS_TIMING_PATH("Postprocess/Raster TAA") },
	{ "Exposure", &RenderPassSettings::exposure, Pass::kExposure PASS_TIMING_PATH("Postprocess/Exposure") },
	{ "Tone mapping", &RenderPassSettings::tone_mapping, Pass::kToneMapping PASS_TIMING_PATH("Postprocess/Tone mapping") },
	{ "FXAA", &RenderPassSettings::fxaa, Pass::kFxaa PASS_TIMING_PATH("Postprocess/FXAA") },
};

static_assert(std::size(kPasses) == render::kRenderPassCount);

#undef PASS_TIMING_PATH


using Resource = render::EPassMapResource;
using DebugView = render::EDebugRenderView;

using PassMask = render::PassMapPassMask;

constexpr PassMask passMask(Pass pass)
{
	return PassMask{ 1 } << static_cast<unsigned>(pass);
}

constexpr PassMask kGiPasses = passMask(Pass::kSsgi) | passMask(Pass::kSoftwareGi);


using GiMethod = render::EGlobalIlluminationMethod;


using AoMethod = render::EAmbientOcclusion;


bool drawPassEnabled(const char* label, const PassControls& pass, RenderPassSettings& settings);
bool isGiPass(Pass pass);
bool isSoftwarePixelGi(GiMethod method);
const char* getGiMethodLabel(GiMethod method, bool compact = false);
PassMask getGiMethodPasses(GiMethod method);
GiMethod getConfiguredGiMethod(const RenderPassSettings& settings);
bool drawGiMethodPicker(const char* label, render::IRenderer& renderer, RenderPassSettings& settings, bool compact = false);
const char* getAoMethodLabel(AoMethod method);
void drawAoMethodPicker(const char* label, render::IRenderer& renderer);
bool wasPassScheduled(render::ERenderPassStatus status);
const char* getPassStatusLabel(render::ERenderPassStatus state);
const PassControls* findPassMapPass(Pass pass);

}  // namespace engine
