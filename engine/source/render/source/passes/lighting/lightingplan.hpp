#pragma once

#include <engine/render/rendersettings.h>


namespace render {

struct LightingInputs
{
	bool isolated_actor;
	bool has_specular_brdf;
	bool has_radiance;
	bool has_irradiance;
	float diffuse_ibl_intensity;
	bool preview_sky;
};

// Decide what to prepare before allocating any ray tracing resources.
struct LightingPlan
{
	EDebugRenderView view;
	bool show_reflection_sources;
	bool show_software_specular;
	bool show_reflection_debug;
	bool show_reflection_color;
	bool show_reflections;
	bool show_ssgi_raw;
	bool show_gi_sky;
	bool show_indirect;
	bool isolate_lighting;
	bool use_indirect;
	bool software_requested;
	bool wants_software_gi;
	bool allow_ssgi;
	bool can_composite_reflections;
	bool wants_ssr;
	bool wants_software_specular;
	bool can_trace_sky;
	bool light_diffuse_ibl;
	bool show_diffuse_ibl;
	bool preview_sky;
};


LightingPlan planLighting(const RenderPassSettings& passes, EDebugRenderView output, ELightingModel model,
	const LightingInputs& inputs);


// Scene preparation can succeed even when the diffuse pipeline is unavailable.
struct LightingPaths
{
	bool use_software_gi;
	bool trace_software_specular;
	bool output_reflection_inputs;
	bool trace_reflections;
	bool hybrid_specular;
	bool use_ssgi;
	bool hybrid_diffuse;
	bool output_ssgi_source;
	bool ssgi_hierarchy;
	bool ssr_hierarchy;
	bool use_diffuse_ibl;
	bool trace_sky_irradiance;
	bool share_primary_rays;
	bool pair_primary_rays;

	// Preserve independent software diffuse and sky paths on target allocation failure.
	void disableReflections();
	void disableScreenDiffuse();
};


LightingPaths resolveLightingPaths(const LightingPlan& plan, const RenderPassSettings& passes,
	bool scene_ready, bool diffuse_ready);

}  // namespace render
