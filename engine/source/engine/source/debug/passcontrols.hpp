#pragma once

#include <engine/render/renderer.h>

#include <span>
#include <string_view>


namespace engine {

using render::RenderPassSettings;

struct PassControls
{
	const char* name;
	bool& (*enabled)(RenderPassSettings&);
	render::ERenderPass pass;
	const char* gpu_path = nullptr;
};

using Pass = render::ERenderPass;
inline constexpr PassControls kPasses[] = {
	{ "GPU mesh culling", [](RenderPassSettings& s) -> bool& { return s.geometry.gpu_mesh_culling; }, Pass::kGpuMeshCulling },
	{ "GPU sorting", [](RenderPassSettings& s) -> bool& { return s.geometry.gpu_sorting; }, Pass::kGpuSorting },
	{ "Depth prepass", [](RenderPassSettings& s) -> bool& { return s.geometry.depth_prepass; }, Pass::kDepthPrepass,
		"/Deferred renderer/Depth prepass" },
	{ "G-buffer", [](RenderPassSettings& s) -> bool& { return s.geometry.gbuffer; }, Pass::kGBuffer },
	{ "Directional shadows", [](RenderPassSettings& s) -> bool& { return s.shadows.directional; }, Pass::kDirectionalShadows },
	{ "Point shadows", [](RenderPassSettings& s) -> bool& { return s.shadows.point; }, Pass::kPointShadows },
	{ "Ambient Occlusion", [](RenderPassSettings& s) -> bool& { return s.ambient_occlusion.enabled; }, Pass::kSsao },
	{ "Point light culling", [](RenderPassSettings& s) -> bool& { return s.direct.tiled_point_lights; }, Pass::kPointLightCulling,
		"/Deferred renderer/Point light culling" },
	{ "Deferred lighting", [](RenderPassSettings& s) -> bool& { return s.direct.enabled; }, Pass::kDeferredLighting },
	{ "Indirect Diffuse", [](RenderPassSettings& s) -> bool& { return s.indirect_diffuse.enabled; }, Pass::kGlobalIllumination },
	{ "SSGI", [](RenderPassSettings& s) -> bool& { return s.indirect_diffuse.ssgi; }, Pass::kSsgi },
	{ "Software GI", [](RenderPassSettings& s) -> bool& { return s.indirect_diffuse.software_gi; }, Pass::kSoftwareGi },
	{ "Sky", [](RenderPassSettings& s) -> bool& { return s.geometry.sky; }, Pass::kSky,
		"/Deferred renderer/Sky" },
	{ "Screen-space reflections", [](RenderPassSettings& s) -> bool& { return s.indirect_specular.ssr; }, Pass::kSsr },
	{ "Indirect Specular", [](RenderPassSettings& s) -> bool& { return s.indirect_specular.software_specular; }, Pass::kSoftwareSpecular },
	{ "Reflection composite", nullptr, Pass::kReflectionComposite,
		"/Deferred renderer/Reflection composite" },
	{ "Forward translucency", [](RenderPassSettings& s) -> bool& { return s.geometry.forward_translucency; }, Pass::kForwardTranslucency,
		"/Deferred renderer/Forward translucency/Raster translucency" },
	{ "Postprocess", [](RenderPassSettings& s) -> bool& { return s.postprocess.enabled; }, Pass::kPostprocess },
	{ "TAA", [](RenderPassSettings& s) -> bool& { return s.postprocess.anti_aliasing.taa; }, Pass::kTaa,
		"/Deferred renderer/Raster TAA" },
	{ "Exposure", [](RenderPassSettings& s) -> bool& { return s.postprocess.exposure.enabled; }, Pass::kExposure },
	{ "Tone mapping", [](RenderPassSettings& s) -> bool& { return s.postprocess.tone_mapping.enabled; }, Pass::kToneMapping,
		"/Deferred renderer/Postprocess/Tone mapping" },
	{ "FXAA", [](RenderPassSettings& s) -> bool& { return s.postprocess.anti_aliasing.fxaa; }, Pass::kFxaa,
		"/Deferred renderer/FXAA" },
};

static_assert(std::size(kPasses) == render::kRenderPassCount);


using Resource = render::EPassMapResource;
using DebugView = render::EDebugRenderView;

using PassMask = uint32_t;
static_assert(render::kRenderPassCount <= 32);

constexpr PassMask passMask(Pass pass)
{
	return pass == Pass::kCount ? 0 : PassMask{ 1 } << static_cast<unsigned>(pass);
}

constexpr PassMask kGiPasses = passMask(Pass::kSsgi) | passMask(Pass::kSoftwareGi);


using GiMethod = render::EGlobalIlluminationMethod;


using AoMethod = render::EAmbientOcclusion;


bool drawPassEnabled(const char* label, const PassControls& pass, RenderPassSettings& settings);
bool isGiPass(Pass pass);
const char* getGiMethodLabel(GiMethod method, bool compact = false);
PassMask getGiMethodPasses(GiMethod method);
bool drawGiMethodPicker(const char* label, render::IRenderer& renderer, RenderPassSettings& settings, bool compact = false);
const char* getAoMethodLabel(AoMethod method);
void drawAoMethodPicker(const char* label, render::IRenderer& renderer);
bool wasPassScheduled(render::ERenderPassStatus status);
const char* getPassStatusLabel(render::ERenderPassStatus state);
const PassControls* findPassMapPass(Pass pass);
std::span<const char* const> getPassTimingPaths(const PassControls& pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& frame);
bool matchesGraphPass(const PassControls& pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& status, std::string_view node);
Pass getGraphPassOwner(std::string_view node, const render::RenderSettings& settings, const render::RenderPassFrameStatus& status);


inline render::EReflectionMethod getConfiguredReflectionMethod(const render::IndirectSpecularSettings& specular)
{
	return render::getReflectionMethod(specular.ssr, specular.software_specular, specular.ssr_fallback);
}


inline void selectReflectionMethod(render::IndirectSpecularSettings& specular, render::EReflectionMethod method)
{
	using enum render::EReflectionMethod;
	const bool both = method == kHybrid || method == kSeparate;
	specular.ssr = both || method == kSsr;
	specular.software_specular = both || method == kSoftware;
	// Keep the reuse preference when either pass is toggled back on from the graph.
	if (both) specular.ssr_fallback = method == kHybrid;
}


inline bool isSoftwarePixelGi(GiMethod method)
{
	return method == GiMethod::kSoftwarePixels || method == GiMethod::kSsgiWithSoftwareGi;
}


inline GiMethod getConfiguredGiMethod(const RenderPassSettings& settings)
{
	if (settings.indirect_diffuse.software_gi)
	{
		return settings.indirect_diffuse.ssgi_fallback ? GiMethod::kSsgiWithSoftwareGi : GiMethod::kSoftwarePixels;
	}
	return settings.indirect_diffuse.ssgi ? GiMethod::kSsgi : GiMethod::kNone;
}


// Apply the shared bounce change only on explicit mode selection, never on project or layout load.
inline void selectGiMethod(render::IndirectDiffuseSettings& diffuse, GiMethod method)
{
	diffuse.software_gi = isSoftwarePixelGi(method);
	diffuse.ssgi = method != GiMethod::kNone;  // Also the fallback when the tracing scene is unavailable.
	diffuse.ssgi_fallback = method == GiMethod::kSsgiWithSoftwareGi;
	if (diffuse.ssgi_fallback)
	{
		diffuse.bounces = 1;
		diffuse.sky_bounce = true;
	}
}


// Reset only the controls owned by this pass. Shared tracing settings and scene lights are independent.
inline void resetRenderPass(render::RenderPassSettings& settings, render::ERenderPass pass, float scene_exposure_ev)
{
	using Pass = render::ERenderPass;
	const render::RenderPassSettings defaults{};
	auto& geometry = settings.geometry;
	auto& diffuse = settings.indirect_diffuse;
	auto& specular = settings.indirect_specular;
	auto& post = settings.postprocess;
	switch (pass)
	{
	case Pass::kGpuMeshCulling:
		geometry.gpu_mesh_culling = defaults.geometry.gpu_mesh_culling;
		geometry.gpu_occlusion_culling = defaults.geometry.gpu_occlusion_culling;
		break;
	case Pass::kGpuSorting: geometry.gpu_sorting = defaults.geometry.gpu_sorting; break;
	case Pass::kDepthPrepass:
		geometry.depth_prepass = defaults.geometry.depth_prepass;
		geometry.lod_error_pixels = defaults.geometry.lod_error_pixels;
		break;
	case Pass::kGBuffer:
		geometry.gbuffer = defaults.geometry.gbuffer;
		geometry.lod_error_pixels = defaults.geometry.lod_error_pixels;
		break;
	case Pass::kDirectionalShadows:
		settings.shadows.directional = defaults.shadows.directional;
		settings.shadows.directional_filter_limit = defaults.shadows.directional_filter_limit;
		break;
	case Pass::kPointShadows:
		settings.shadows.point = defaults.shadows.point;
		settings.shadows.point_filtering = defaults.shadows.point_filtering;
		settings.shadows.point_pcss = defaults.shadows.point_pcss;
		settings.shadows.point_strength_percent = defaults.shadows.point_strength_percent;
		break;
	case Pass::kSsao:
		settings.ambient_occlusion = defaults.ambient_occlusion;
		settings.denoising.ao = defaults.denoising.ao;
		break;
	case Pass::kPointLightCulling: settings.direct.tiled_point_lights = defaults.direct.tiled_point_lights; break;
	case Pass::kDeferredLighting:
		settings.denoising.sky = defaults.denoising.sky;
		settings.direct.enabled = defaults.direct.enabled;
		specular.anti_aliasing = defaults.indirect_specular.anti_aliasing;
		diffuse.sky_visibility = defaults.indirect_diffuse.sky_visibility;
		diffuse.sky_nrd_relax = defaults.indirect_diffuse.sky_nrd_relax;
		diffuse.sky_trace_distance = defaults.indirect_diffuse.sky_trace_distance;
		break;
	case Pass::kGlobalIllumination:
	case Pass::kSsgi:
	case Pass::kSoftwareGi:
	{
		settings.denoising.gi_reblur = defaults.denoising.gi_reblur;
		settings.denoising.gi_relax = defaults.denoising.gi_relax;
		settings.denoising.bilateral_samples = defaults.denoising.bilateral_samples;
		settings.denoising.bilateral_moving_samples = defaults.denoising.bilateral_moving_samples;
		const auto sky = diffuse;
		diffuse = defaults.indirect_diffuse;
		diffuse.sky_visibility = sky.sky_visibility;
		diffuse.sky_nrd_relax = sky.sky_nrd_relax;
		diffuse.sky_trace_distance = sky.sky_trace_distance;
		break;
	}
	case Pass::kSky: geometry.sky = defaults.geometry.sky; break;
	case Pass::kSsr:
		specular.ssr = defaults.indirect_specular.ssr;
		specular.ssr_noise_pattern = defaults.indirect_specular.ssr_noise_pattern;
		specular.ssr_trace_method = defaults.indirect_specular.ssr_trace_method;
		specular.ssr_step_count = defaults.indirect_specular.ssr_step_count;
		specular.ssr_max_trace_distance = defaults.indirect_specular.ssr_max_trace_distance;
		break;
	case Pass::kSoftwareSpecular:
		settings.denoising.specular = defaults.denoising.specular;
		specular.software_specular = defaults.indirect_specular.software_specular;
		specular.ssr_fallback = defaults.indirect_specular.ssr_fallback;
		specular.resolution = defaults.indirect_specular.resolution;
		break;
	case Pass::kForwardTranslucency: geometry.forward_translucency = defaults.geometry.forward_translucency; break;
	case Pass::kPostprocess:
		post.enabled = defaults.postprocess.enabled;
		post.anti_aliasing.fxaa_search_steps = defaults.postprocess.anti_aliasing.fxaa_search_steps;
		break;
	case Pass::kTaa:
		post.anti_aliasing.taa = defaults.postprocess.anti_aliasing.taa;
		post.anti_aliasing.taa_jitter = defaults.postprocess.anti_aliasing.taa_jitter;
		post.anti_aliasing.taa_debug_view = defaults.postprocess.anti_aliasing.taa_debug_view;
		break;
	case Pass::kExposure:
		post.exposure = defaults.postprocess.exposure;
		post.exposure.ev = scene_exposure_ev;
		break;
	case Pass::kToneMapping: post.tone_mapping = defaults.postprocess.tone_mapping; break;
	case Pass::kFxaa:
		post.anti_aliasing.fxaa = defaults.postprocess.anti_aliasing.fxaa;
		post.anti_aliasing.fxaa_search_steps = defaults.postprocess.anti_aliasing.fxaa_search_steps;
		if (post.anti_aliasing.fxaa)
		{
			post.anti_aliasing.taa = false;
		}
		break;
	case Pass::kReflectionComposite:
	case Pass::kCount: break;
	}
}

}  // namespace engine
