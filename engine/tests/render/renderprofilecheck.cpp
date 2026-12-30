#include <engine/settings.h>

#include <array>
#include <cstdio>


int main()
{
	const auto profile = engine::loadSettingsFromFile("samples/borealshowcase/config/software_tracing_settings.json");
	const auto& window = profile->engine_settings;
	const auto& renderer = profile->render_settings;
	const auto& passes = renderer.passes;
	const auto& diffuse = passes.indirect_diffuse;
	const auto& specular = passes.indirect_specular;
	const auto& tracing = passes.ray_tracing;

	if (!window.fullscreen || window.frame_rate_limit != 30 || window.window_width != 1920 || window.window_height != 1080 ||
		window.default_scene_name != "intel_sponza" || renderer.render_width != 1920 || renderer.render_height != 1080)
	{
		std::puts("Expected the fullscreen 1080p Sponza profile. Run from the repository root.");
		return 1;
	}

	constexpr std::array<uint32_t, 2> half_size{ 960, 540 };
	if (render::getSoftwareGiPixelTraceSize(renderer.render_width, renderer.render_height, diffuse.resolution) != half_size ||
		render::getSoftwareGiPixelTraceSize(renderer.render_width, renderer.render_height, specular.resolution) != half_size)
	{
		return 2;
	}
	if (!diffuse.usesBrdfBounces() || diffuse.bounces != 2 || diffuse.rays_per_pixel != 1 || diffuse.ssgi_fallback ||
		diffuse.denoiser != render::ESoftwareGiDenoiser::kReblur || !diffuse.sky_bounce)
	{
		return 3;
	}
	if (!specular.software_specular || !specular.ssr || !specular.ssr_fallback || specular.ssr_step_count != 64 ||
		specular.ssr_trace_method != render::ESsgiTraceMethod::kLinear)
	{
		return 4;
	}
	if (!tracing.sun_csm || !tracing.hit_lighting_cache || !tracing.sky_bounce_cache ||
		tracing.compaction != render::ERayCompactionMode::kAnyHitAndBounces)
	{
		return 5;
	}
	if (passes.shadows.directional_filter_limit != render::EDirectionalFilterLimit::kScene ||
		renderer.ambient_occlusion != render::EAmbientOcclusion::kXeGtao)
	{
		return 6;
	}

	std::puts("Software tracing profile OK");
	return 0;
}
