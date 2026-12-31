#include "shaderpermutation.hpp"

#include <algorithm>
#include <utility>


namespace render {

std::optional<std::vector<ShaderDefine>> gBufferDefines(EGBufferVariant variant)
{
	switch (variant)
	{
	case EGBufferVariant::kMesh:      return std::vector<ShaderDefine>{};
	case EGBufferVariant::kFoliage:   return std::vector<ShaderDefine>{ { L"BOREAL_FOLIAGE", L"1" } };
	case EGBufferVariant::kInstances: return std::vector<ShaderDefine>{ { L"BOREAL_GPU_MESH_INSTANCES", L"1" } };
	case EGBufferVariant::kBatched:   return std::vector<ShaderDefine>{ { L"BOREAL_GPU_GBUFFER", L"1" }, { L"BOREAL_GPU_MESH_INSTANCES", L"1" } };
	}
	return std::nullopt;
}


std::optional<std::vector<ShaderDefine>> adaptiveDefines(EAdaptiveKernel kernel, bool specular, bool large_blocks)
{
	if (kernel != EAdaptiveKernel::kClassify && (specular || large_blocks))
	{
		return std::nullopt;
	}
	switch (kernel)
	{
	case EAdaptiveKernel::kMask: return std::vector<ShaderDefine>{ { L"ADAPTIVE_MASK_RAYS", L"1" } };
	case EAdaptiveKernel::kReconstruct: return std::vector<ShaderDefine>{};
	case EAdaptiveKernel::kClassify:
	{
		std::vector<ShaderDefine> defines = { { L"ADAPTIVE_CLASSIFY", L"1" } };
		if (large_blocks)
		{
			defines.push_back({ L"ADAPTIVE_LARGE_BLOCKS", L"1" });
		}
		if (specular)
		{
			defines.push_back({ L"ADAPTIVE_SPECULAR", L"1" });
		}
		return defines;
	}
	}
	return std::nullopt;
}


bool normalizeDefines(std::vector<ShaderDefine>& defines, std::wstring& error)
{
	std::ranges::sort(defines, {}, &ShaderDefine::name);
	for (size_t i = 0; i < defines.size(); ++i)
	{
		const auto& define = defines[i];
		if (define.name.empty() || define.name.find_first_of(L"= \r\n\t") != std::wstring::npos)
		{
			error = L"Invalid shader define name: " + define.name;
			return false;
		}
		if (i && define.name == defines[i - 1].name && define.value != defines[i - 1].value)
		{
			error = L"Conflicting shader definitions for " + define.name;
			return false;
		}
	}
	defines.erase(std::unique(defines.begin(), defines.end()), defines.end());
	return true;
}


uint64_t ShaderPermutation::id() const
{
	// FNV-1a over NUL-delimited UTF-16 code units, with explicit little-endian byte order.
	uint64_t hash = 14695981039346656037ull;
	const auto append = [&](std::wstring_view field)
	{
		for (size_t i = 0; i <= field.size(); ++i)
		{
			const uint16_t c = i < field.size() ? static_cast<uint16_t>(field[i]) : 0;
			hash = (hash ^ (c & 255u)) * 1099511628211ull;
			hash = (hash ^ (c >> 8)) * 1099511628211ull;
		}
	};
	append(source);
	append(entry);
	append(profile);
	for (const auto& define : defines)
	{
		append(define.name);
		append(define.value);
	}
	return hash;
}


namespace {

using Defines = std::vector<ShaderDefine>;

struct Registry
{
	std::vector<ShaderPermutation> stages;

	void stage(std::wstring_view path, const wchar_t* entry, const wchar_t* profile, Defines defines)
	{
		std::ranges::sort(defines, {}, &ShaderDefine::name);
		stages.push_back({ L"engine:/" + std::wstring(path) + L".hlsl", entry, profile, std::move(defines) });
	}

	void compute(std::wstring_view path, Defines defines = {})
	{
		stage(path, L"computeShader", L"cs_6_6", std::move(defines));
	}

	void graphics(std::wstring_view path, const Defines& defines = {})
	{
		stage(path, L"vertexShader", L"vs_6_6", defines);
		stage(path, L"pixelShader", L"ps_6_6", defines);
	}

	void kernels(std::wstring_view path, std::initializer_list<const wchar_t*> flags, const Defines& common = {})
	{
		for (const auto* flag : flags)
		{
			auto defines = common;
			if (flag)
			{
				defines.push_back({ flag, L"1" });
			}
			compute(path, std::move(defines));
		}
	}
};


void registerGeometry(Registry& r)
{
	for (const auto* path : { L"geometry/depth_prepass", L"lighting/shadows/directional_shadow_depth" })
	{
		const bool shadow = std::wstring_view(path).starts_with(L"lighting/");
		const auto* indirect = shadow ? L"BOREAL_BATCHED_SHADOWS" : L"BOREAL_GPU_MESH_INSTANCES";
		r.stage(path, L"vertexShader", L"vs_6_6", {});
		r.stage(path, L"vertexShader", L"vs_6_6", { { indirect, L"1" } });
		r.graphics(path, { { L"ALPHA_MASKED", L"1" } });
		r.graphics(path, { { L"ALPHA_MASKED", L"1" }, { L"BOREAL_FOLIAGE", L"1" } });
		r.graphics(path, { { L"ALPHA_MASKED", L"1" }, { indirect, L"1" } });
	}
	r.graphics(L"geometry/depth_prepass", { { L"ALPHA_MASKED", L"1" }, { L"OBJECT_PICKING", L"1" } });
	r.graphics(L"editor/selection", { { L"ALPHA_MASKED", L"1" } });
	r.graphics(L"translucency/forward_translucency", { { L"BOREAL_GPU_TRANSLUCENCY", L"1" } });
	r.graphics(L"debug/pass_resource_preview", { { L"CUBE_PREVIEW", L"1" } });
	r.kernels(L"common/screenspace/screen_space_depth_pyramid", { nullptr, L"DEPTH_PYRAMID_COPY", L"DEPTH_PYRAMID_MAX" });
}


void registerLighting(Registry& r)
{
	r.kernels(L"lighting/direct/point_light_culling", { nullptr, L"BOREAL_POINT_LIGHT_CULLING_STATS" });
	r.compute(L"lighting/shadows/csm_receiver_mask", { { L"CSM_CASCADE_SIZE", std::to_wstring(kShaderCascadeSize) }, { L"CSM_RECEIVER_GROUP_SIZE", std::to_wstring(kShaderReceiverGroup) } });
	r.compute(L"lighting/shadows/csm_translucent_receivers", { { L"CSM_CASCADE_SIZE", std::to_wstring(kShaderCascadeSize) }, { L"CSM_CULL_GROUP_SIZE", std::to_wstring(kShaderCullGroup) } });
	r.graphics(L"lighting/specular/ssr_composite", { { L"REFLECTION_DEBUG_OUTPUT", L"1" } });
	r.graphics(L"lighting/diffuse/ssgi_filter", { { L"SSGI_TEMPORAL", L"1" } });
	for (unsigned mask = 0; mask < 4; ++mask)
	{
		Defines defines = { { L"POINT_SHADOW_MAP_COUNT", std::to_wstring(kShaderPointShadowCount) }, { L"POINT_SHADOW_SLOT_VECTORS", std::to_wstring(kShaderPointShadowVectors) },
			{ L"SKY_IRRADIANCE_REGISTER", L"t" + std::to_wstring(kShaderSkyRegister) } };
		if (mask & 1) defines.push_back({ L"SSGI_SOURCE", L"1" });
		if (mask & 2) defines.push_back({ L"SSR_COMPOSITION", L"1" });
		r.graphics(L"lighting/direct/deferred_lighting", defines);
	}

	constexpr auto gtao = L"lighting/ambientocclusion/xegtao";
	for (unsigned stage = 0; stage <= 4; ++stage)
	{
		for (unsigned quality = 0; quality < (stage == 1 ? kShaderGtaoQualities : 1u); ++quality)
		{
			Defines defines = { { L"XE_GTAO_PASS", std::to_wstring(stage) } };
			if (stage == 1) defines.push_back({ L"XE_GTAO_QUALITY", std::to_wstring(quality) });
			r.compute(gtao, defines);
			if (stage <= 1)
			{
				defines.push_back({ L"XE_GTAO_USE_DEFAULT_CONSTANTS", L"0" });
				r.compute(gtao, defines);
			}
		}
	}
	r.kernels(L"lighting/denoising/nrd_denoiser_input", { nullptr, L"NRD_SKY_INPUT", L"NRD_SPECULAR_INPUT", L"NRD_XEGTAO_INPUT" });
}


void registerIndirect(Registry& r)
{
	r.kernels(L"lighting/diffuse/diffuse_primary", { nullptr, L"SKY_GENERATE_RAYS", L"SKY_ADAPTIVE_RESOLVE", L"SKY_RESAMPLE", L"SKY_UNPACK_NRD" });
	r.kernels(L"lighting/indirect/ray_generation", { L"SOFTWARE_GI_SHADOW_RAYS", L"SOFTWARE_GI_BOUNCE_RAYS" });
	for (bool decals : { false, true })
	{
		Defines material;
		if (decals) material.push_back({ L"BOREAL_RAY_MESH_DECALS", L"1" });
		r.kernels(L"lighting/indirect/hit_lighting", { L"SOFTWARE_GI_BOUNCE_RADIANCE" }, material);
		Defines local = material;
		local.push_back({ L"SOFTWARE_GI_PIXEL_RADIANCE", L"1" });
		local.push_back({ L"SOFTWARE_GI_ACCUMULATED_BOUNCES", L"1" });
		local.push_back({ L"SOFTWARE_GI_HIT_LIGHTING_CACHE", L"1" });
		local.push_back({ L"SOFTWARE_GI_BRDF_CACHE", L"1" });
		r.kernels(L"lighting/indirect/hit_lighting", { nullptr, L"SOFTWARE_GI_LOCAL_SHARING" }, local);
		Defines continuation = material;
		continuation.push_back({ L"SOFTWARE_GI_BOUNCE_RADIANCE", L"1" });
		continuation.push_back({ L"SOFTWARE_GI_CONTINUE_BRDF", L"1" });
		r.kernels(L"lighting/indirect/hit_lighting", { nullptr, L"SOFTWARE_GI_BRDF_CACHE" }, continuation);
		material.push_back({ L"SOFTWARE_GI_BOUNCE_RAYS", L"1" });
		material.push_back({ L"SOFTWARE_GI_BRDF_BOUNCES", L"1" });
		r.kernels(L"lighting/indirect/ray_generation", { nullptr, L"SOFTWARE_GI_BRDF_CACHE" }, material);
		material.push_back({ L"SOFTWARE_GI_SPECULAR", L"1" });
		r.kernels(L"lighting/indirect/ray_generation", { nullptr, L"SOFTWARE_GI_BRDF_CACHE" }, material);
	}
	r.kernels(L"lighting/indirect/ray_generation", { L"SOFTWARE_GI_BOUNCE_RAYS" }, { { L"SOFTWARE_GI_HIT_LIGHTING_CACHE", L"1" } });
	r.kernels(L"lighting/indirect/software_gi_sun_shadow", { nullptr, L"SOFTWARE_GI_MERGE_SUN_SHADOW" });
	r.kernels(L"lighting/diffuse/software_gi_sky", { nullptr, L"SOFTWARE_GI_GENERATE_SKY_RAYS" });
	r.compute(L"lighting/diffuse/software_gi_pixel_history");
	r.kernels(L"lighting/diffuse/software_gi_sky",
		{ nullptr, L"SOFTWARE_GI_GENERATE_SKY_RAYS", L"SOFTWARE_GI_CLAIM_SKY_CACHE", L"SOFTWARE_GI_TERMINAL_SKY" },
		{ { L"SOFTWARE_GI_SKY_CACHE", L"1" } });
	for (bool specular : { false, true })
	{
		Defines common;
		if (specular) common.push_back({ L"SOFTWARE_GI_SPECULAR", L"1" });
		r.graphics(L"lighting/diffuse/software_gi_pixel_resolve", common);
		r.kernels(L"lighting/diffuse/software_gi_pixel_history", { L"SOFTWARE_GI_GENERATE_RAYS" }, common);
		for (bool cache : { false, true })
		{
			auto defines = common;
			defines.push_back({ L"SOFTWARE_GI_PIXEL_RADIANCE", L"1" });
			if (cache) defines.push_back({ L"SOFTWARE_GI_HIT_LIGHTING_CACHE", L"1" });
			const auto* path = L"lighting/indirect/hit_lighting";
			r.kernels(path, { nullptr, L"SOFTWARE_GI_ACCUMULATED_BOUNCES" }, defines);
			defines.push_back({ L"BOREAL_RAY_MESH_DECALS", L"1" });
			r.kernels(path, { nullptr, L"SOFTWARE_GI_ACCUMULATED_BOUNCES" }, defines);
		}
	}
}


void registerTraversal(Registry& r)
{
	r.kernels(L"raytracing/traversal/dxr_trace", { nullptr, L"RAY_TRACE_ANY" });
	r.kernels(L"raytracing/ray_compaction", { nullptr, L"RAY_COMPACT_SCATTER", L"RAY_COMPACT_INDICES" });
	r.kernels(L"raytracing/ray_sorting", { nullptr, L"RAY_SORT_HISTOGRAM", L"RAY_SORT_PREFIX" });
	r.kernels(L"raytracing/bvh/radeon_alternate_roots", { nullptr, L"SHARED_WIDE_REFIT" });
	constexpr auto build = L"raytracing/bvh/radeon_wide_build";
	r.kernels(L"raytracing/bvh/radeon_treelet_optimize", { nullptr, L"TREELET_INIT", L"TREELET_BUILD_STATS" });
	for (unsigned size : { 1u, 2u, 4u, 8u })
	{
		r.kernels(build, { nullptr, L"WIDE_EMIT", L"WIDE_BUILD_STATS" }, { { L"WIDE_LEAF_CLUSTERS", std::to_wstring(size) } });
	}
	Defines shared = { { L"WIDE_SHARED_BUILD", L"1" }, { L"WIDE_LEAF_CLUSTERS", L"2" } };
	r.kernels(build, { nullptr, L"WIDE_EMIT", L"WIDE_DEPTH_FIRST_LINKS", L"WIDE_SAH_INIT", L"WIDE_SAH_PLAN" }, shared);
	shared.push_back({ L"WIDE_BUILD_STATS", L"1" });
	r.kernels(build, { nullptr, L"WIDE_EMIT" }, shared);

	for (bool any : { false, true })
	{
		for (bool indirect : { false, true })
		{
			Defines common;
			if (any) common.push_back({ L"RAY_TRACE_ANY", L"1" });
			if (indirect) common.push_back({ L"RAY_TRACE_INDIRECT", L"1" });
			for (unsigned size : { 1u, 2u })
			{
				auto defines = common;
				defines.push_back({ L"WIDE_LEAF_CLUSTERS", std::to_wstring(size) });
				if (!any) defines.push_back({ L"WIDE_CLOSEST_RAYS_PER_LANE", std::to_wstring(kShaderClosestRaysPerLane) });
				r.compute(L"raytracing/traversal/radeon_wide_trace", defines);
			}
			for (bool world : { false, true })
			{
				auto defines = common;
				if (world) defines.push_back({ L"RAY_TRACE_WORLD_SPACE_ONLY", L"1" });
				r.kernels(L"raytracing/traversal/radeon_shared_wide_trace", { nullptr, L"RAY_TRACE_SAMPLE_TRAVERSAL" }, defines);
			}
		}
	}
}

}  // namespace


// Compile development variants to validate the complete registry, but keep them out of Deploy.
bool ShaderPermutation::developmentOnly() const
{
	if (source.starts_with(L"engine:/debug/") || source.starts_with(L"engine:/editor/") ||
		source == L"engine:/raytracing/ray_trace_stats.hlsl")
	{
		return true;
	}
	return std::ranges::any_of(defines, [](const auto& define)
	{
		return define.name == L"OBJECT_PICKING" || define.name == L"REFLECTION_DEBUG_OUTPUT" ||
			define.name == L"BOREAL_POINT_LIGHT_CULLING_STATS" || define.name == L"TREELET_BUILD_STATS" ||
			define.name == L"WIDE_BUILD_STATS" || define.name == L"RAY_TRACE_SAMPLE_TRAVERSAL";
	});
}


std::span<const ShaderPermutation> registeredPermutations()
{
	static const auto permutations = []
	{
		Registry registry;
		auto& result = registry.stages;
		const auto logical = [](std::string_view name)
		{
			return L"engine:/" + std::wstring(name.begin(), name.end()) + L".hlsl";
		};
		for (auto geometry : { EGBufferVariant::kMesh, EGBufferVariant::kFoliage, EGBufferVariant::kInstances, EGBufferVariant::kBatched })
		{
			const auto geometry_defines = gBufferDefines(geometry);
			if (!geometry_defines)
			{
				continue;
			}
			result.push_back({ logical(kGBufferShader), L"vertexShader", L"vs_6_6", *geometry_defines });
			result.push_back({ logical(kGBufferShader), L"pixelShader", L"ps_6_6", *geometry_defines });
		}
		const auto add = [&](EAdaptiveKernel kernel, bool specular = false, bool large = false)
		{
			if (auto defines = adaptiveDefines(kernel, specular, large))
			{
				result.push_back({ logical(kAdaptiveShader), L"computeShader", L"cs_6_6", std::move(*defines) });
			}
		};
		for (bool specular : { false, true })
		{
			add(EAdaptiveKernel::kClassify, specular);
			add(EAdaptiveKernel::kClassify, specular, true);
		}
		add(EAdaptiveKernel::kMask);
		add(EAdaptiveKernel::kReconstruct);
		for (const auto* path : {
			L"debug/frame_preview", L"debug/pass_resource_preview", L"editor/editor_grid", L"editor/outline",
			L"geometry/mesh_decals",
			L"lighting/ambientocclusion/ssao_blur", L"lighting/ambientocclusion/ssao_raster",
			L"lighting/diffuse/screen_space_global_illumination", L"lighting/diffuse/ssgi_filter", L"lighting/diffuse/ssgi_composite",
			L"lighting/shadows/shadow_resolve", L"lighting/sky", L"lighting/specular/screen_space_reflections",
			L"lighting/specular/ssr_composite", L"postprocess/antialiasing/fxaa", L"postprocess/antialiasing/taa_raster",
			L"postprocess/postprocess", L"terrain/gbuffer_terrain", L"translucency/forward_translucency", L"ui/textured" })
		{
			registry.graphics(path);
		}
		for (const auto* path : {
			L"geometry/culling/gpu_culling", L"geometry/culling/gpu_mesh_depth_sort", L"geometry/culling/gpu_mesh_draw_commands",
			L"geometry/culling/gpu_mesh_instance_culling", L"geometry/culling/gpu_mesh_transform_scatter",
			L"lighting/ambientocclusion/ssao_blur_compute", L"lighting/ambientocclusion/ssao_compute",
			L"lighting/diffuse/diffuse_hit_reprojection", L"lighting/diffuse/diffuse_screen_trace", L"lighting/direct/point_light_sort",
			L"lighting/indirect/hit_lighting_cache", L"lighting/shadows/csm_caster_culling", L"postprocess/antialiasing/taa_compute",
			L"postprocess/exposure/exposure_histogram", L"postprocess/exposure/exposure_resolve", L"raytracing/bvh/radeon_surface_update",
			L"raytracing/ray_scene_hits", L"raytracing/ray_trace_stats", L"translucency/translucent_sort" })
		{
			registry.compute(path);
		}
		registerGeometry(registry);
		registerLighting(registry);
		registerIndirect(registry);
		registerTraversal(registry);
		return std::move(registry.stages);
	}();
	return permutations;
}


bool validatePermutation(const ShaderPermutation& request, std::wstring& error)
{
	// Project and vendor shaders have independent registries.
	if (!request.source.starts_with(L"engine:/") ||
		std::ranges::find(registeredPermutations(), request) != registeredPermutations().end())
	{
		return true;
	}

	error = L"Unsupported permutation: " + request.source + L" " + request.entry + L" " + request.profile;
	for (const auto& define : request.defines)
	{
		error += L" " + define.name + L"=" + define.value;
	}
	return false;
}

}  // namespace render
