#pragma once

#include <engine/render/renderpassstatus.h>
#include <engine/render/rendersettings.h>

#include <cstdint>


namespace render {

struct LightingInputs
{
	bool isolated_actor;
	bool has_specular_brdf;
	bool has_radiance;
	bool has_irradiance;
	float diffuse_ibl_intensity;
	bool preview_sky;
	bool preview_ao = false;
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
	bool draw_deferred;
	bool allow_direct_shadows;
	bool preview_ao;
	bool can_apply_ao;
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
	bool screen_trace_sky;
	bool output_ssgi_source;
	bool ssgi_hierarchy;
	bool ssr_hierarchy;
	bool use_diffuse_ibl;
	bool ao_for_lighting;
	bool trace_sky_irradiance;
	bool share_primary_rays;
	bool pair_primary_rays;

	bool shouldLimitSpecularBounces(uint32_t declared) const
	{
		return declared > 1 && trace_software_specular && !use_software_gi;
	}

	// Preserve independent software diffuse and sky paths on target allocation failure.
	void disableScreenDiffuse();
};


LightingPaths resolveLightingPaths(const LightingPlan& plan, const RenderPassSettings& passes,
	bool scene_ready, bool diffuse_ready);

// These guards are evaluated when the graph declares paired shadow passes, before any cache query.
struct ShadowPairingPlan
{
	bool sky_only;
	bool reproject;
	bool hit_cache;
	bool sun_shadows;
	bool point_shadows;
	bool sun_csm;

	bool allowed() const { return !sky_only && !reproject && !hit_cache; }
	bool pairSun() const { return allowed() && sun_shadows && !sun_csm; }
	bool pairPoint() const { return allowed() && point_shadows; }
};


#ifndef BOREAL_DEPLOY
RayPairingStatus getRayPairingStatus(const RayTracingSettings& settings, const LightingPaths& paths,
	const ShadowPairingPlan& shadows, bool primary_recorded, bool sun_recorded, bool point_recorded);
#endif

}  // namespace render
