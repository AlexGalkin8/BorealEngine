#include "shaderpermutation.hpp"

#ifdef BOREAL_COOKED_PERMUTATIONS
#include "cookedpermutations.hpp"
#include <cstring>
#include <map>
#endif

#include <algorithm>
#include <iostream>
#include <set>
#include <stdexcept>


namespace {

void check(bool condition, const char* message)
{
	if (!condition)
	{
		throw std::runtime_error(message);
	}
}

#ifdef BOREAL_COOKED_PERMUTATIONS
void checkCookedContainer(std::string_view bytes)
{
	// DXBC starts with a 32-byte header followed by offsets to the tagged parts.
	check(bytes.size() >= 32 && bytes.starts_with("DXBC"), "Invalid cooked bytecode");
	const auto read = [bytes](size_t offset)
	{
		uint32_t value = 0;
		std::memcpy(&value, bytes.data() + offset, sizeof(value));
		return value;
	};
	const uint32_t count = read(28);
	check(read(24) == bytes.size() && count <= (bytes.size() - 32) / 4, "Invalid DXBC header");
	bool has_program = false;
	for (size_t index = 0; index < count; ++index)
	{
		const size_t offset = read(32 + index * 4);
		check(offset <= bytes.size() - 8 && read(offset + 4) <= bytes.size() - offset - 8, "Invalid DXBC part");
		const auto tag = bytes.substr(offset, 4);
		check(tag != "STAT" && tag != "ILDB" && tag != "SDBG", "Deploy bytecode contains reflection or debug data");
		has_program |= tag == "DXIL";
	}
	check(has_program, "Missing DXIL program");
}
#endif


void run()
{
	using namespace render;
	std::wstring error;
	std::set<uint64_t> ids;
	const auto variants = registeredPermutations();
	std::set<std::wstring> sources;
	for (const auto& shader : variants)
	{
		sources.insert(shader.source);
		const bool materials = shader.source == L"engine:/lighting/indirect/hit_lighting.hlsl" ||
			(shader.source == L"engine:/lighting/indirect/ray_generation.hlsl" &&
				std::ranges::find(shader.defines, L"SOFTWARE_GI_BRDF_BOUNCES", &ShaderDefine::name) != shader.defines.end());
		auto other = shader;
		const auto decals = std::erase_if(other.defines, [](const ShaderDefine& d) { return d.name == L"BOREAL_RAY_MESH_DECALS"; });
		check(!decals || materials, "Unexpected decal lookup outside hit materials");
		if (!materials) continue;
		if (!decals) other.defines.insert(other.defines.begin(), ShaderDefine{ L"BOREAL_RAY_MESH_DECALS", L"1" });
		check(validatePermutation(other, error), "Missing paired hit material permutation");
	}
	check(sources.size() == 66 && variants.size() == 246, "Unexpected shader registry coverage");
	check(std::ranges::count_if(variants, &ShaderPermutation::developmentOnly) == 33, "Unexpected development-only shader count");
	ShaderPermutation dxr{ L"engine:/raytracing/traversal/dxr_trace.hlsl", L"computeShader", L"cs_6_6", {} };
	check(validatePermutation(dxr, error) && !dxr.developmentOnly(), "Missing DXR closest-hit query");
	dxr.defines.push_back({ L"RAY_TRACE_ANY", L"1" });
	check(validatePermutation(dxr, error) && !dxr.developmentOnly(), "Missing DXR visibility query");
	dxr.defines.push_back({ L"RAY_TRACE_INDIRECT", L"1" });
	check(!validatePermutation(dxr, error), "DXR must reject software scheduling options");
	for (const auto* size : { L"1", L"2", L"4", L"8" })
	{
		ShaderPermutation build{ L"engine:/raytracing/bvh/radeon_wide_build.hlsl", L"computeShader", L"cs_6_6",
			{ { L"WIDE_BUILD_STATS", L"1" }, { L"WIDE_LEAF_CLUSTERS", size } } };
		check(validatePermutation(build, error) && build.developmentOnly(), "Missing leaf allocation statistics");
		build.defines.insert(build.defines.begin() + 1, ShaderDefine{ L"WIDE_EMIT", L"1" });
		check(!validatePermutation(build, error), "Standalone emit does not write statistics");
		build.defines.erase(build.defines.begin());
		check(validatePermutation(build, error) && !build.developmentOnly(), "Missing standalone emit");
		ShaderPermutation trace{ L"engine:/raytracing/traversal/radeon_wide_trace.hlsl", L"computeShader", L"cs_6_6",
			{ { L"RAY_TRACE_ANY", L"1" }, { L"WIDE_LEAF_CLUSTERS", size } } };
		check(validatePermutation(trace, error) == (std::wstring_view(size) == L"1" || std::wstring_view(size) == L"2"),
			"Traversal must use either single-triangle or clustered leaves");
	}
	ShaderPermutation treelet{ L"engine:/raytracing/bvh/radeon_treelet_optimize.hlsl", L"computeShader", L"cs_6_6",
		{ { L"TREELET_BUILD_STATS", L"1" }, { L"TREELET_INIT", L"1" } } };
	check(!validatePermutation(treelet, error), "Treelet initialization does not write statistics");
	check(sources.contains(L"engine:/editor/selection.hlsl") && sources.contains(L"engine:/editor/outline.hlsl"),
		"Missing editor selection or outline shaders");
	check(validatePermutation({ L"engine:/geometry/mesh_decals.hlsl", L"vertexShader", L"vs_6_6", {} }, error), "Missing decal VS");
	check(validatePermutation({ L"engine:/geometry/mesh_decals.hlsl", L"pixelShader", L"ps_6_6", {} }, error), "Missing decal PS");
	ShaderPermutation indices{ L"engine:/raytracing/ray_compaction.hlsl", L"computeShader", L"cs_6_6", { { L"RAY_COMPACT_INDICES", L"1" } } };
	check(validatePermutation(indices, error), "Missing active index compaction");
	indices.defines.push_back({ L"RAY_COMPACT_SCATTER", L"1" });
	check(!validatePermutation(indices, error), "Index compaction cannot scatter packed hits");
	ShaderPermutation local{ L"engine:/lighting/indirect/hit_lighting.hlsl", L"computeShader", L"cs_6_6",
		{ { L"SOFTWARE_GI_ACCUMULATED_BOUNCES", L"1" }, { L"SOFTWARE_GI_BRDF_CACHE", L"1" },
			{ L"SOFTWARE_GI_HIT_LIGHTING_CACHE", L"1" }, { L"SOFTWARE_GI_PIXEL_RADIANCE", L"1" } } };
	check(validatePermutation(local, error), "Missing BRDF sample publication");
	auto lambert = local;
	lambert.defines.erase(lambert.defines.begin() + 1);
	check(validatePermutation(lambert, error) && lambert.id() != local.id(), "Missing separate Lambert hit shading");
	local.defines.insert(local.defines.begin() + 3, ShaderDefine{ L"SOFTWARE_GI_LOCAL_SHARING", L"1" });
	check(validatePermutation(local, error), "Missing diffuse-only hit sharing");
	local.defines.insert(local.defines.begin(), ShaderDefine{ L"BOREAL_RAY_MESH_DECALS", L"1" });
	check(validatePermutation(local, error), "Missing diffuse-only hit sharing with mesh decals");
	local.defines.push_back({ L"SOFTWARE_GI_SPECULAR", L"1" });
	check(!validatePermutation(local, error), "Local hit sharing accepted for reflections");
	ShaderPermutation continuation{ L"engine:/lighting/indirect/hit_lighting.hlsl", L"computeShader", L"cs_6_6",
		{ { L"SOFTWARE_GI_BOUNCE_RADIANCE", L"1" }, { L"SOFTWARE_GI_CONTINUE_BRDF", L"1" } } };
	check(validatePermutation(continuation, error), "Missing BRDF continuation in hit lighting");
	continuation.defines.insert(continuation.defines.begin() + 1, ShaderDefine{ L"SOFTWARE_GI_BRDF_CACHE", L"1" });
	check(validatePermutation(continuation, error), "Missing cached terminal BRDF continuation");
	continuation.defines.pop_back();
	check(!validatePermutation(continuation, error), "Sky cache accepted without a continuation");
	ShaderPermutation bounce{ L"engine:/lighting/indirect/ray_generation.hlsl", L"computeShader", L"cs_6_6",
		{ { L"SOFTWARE_GI_BOUNCE_RAYS", L"1" }, { L"SOFTWARE_GI_BRDF_BOUNCES", L"1" } } };
	for (bool cached : { false, true })
	{
		if (cached) bounce.defines.push_back({ L"SOFTWARE_GI_BRDF_CACHE", L"1" });
		check(validatePermutation(bounce, error), "Missing diffuse BRDF bounce shader");
		auto reflection = bounce;
		reflection.defines.push_back({ L"SOFTWARE_GI_SPECULAR", L"1" });
		check(validatePermutation(reflection, error) && reflection.id() != bounce.id(), "Missing dedicated specular BRDF bounce shader");
		reflection.defines.erase(reflection.defines.begin() + 1);
		check(!validatePermutation(reflection, error), "Specular generator accepted without BRDF sampling");
	}
	bounce.defines.erase(bounce.defines.begin() + 1);
	check(!validatePermutation(bounce, error), "BRDF cache accepted without BRDF sampling");
#ifdef BOREAL_COOKED_PERMUTATIONS
	std::map<std::string_view, const uint8_t*> blobs;
#endif
	for (const auto& shader : variants)
	{
		check(ids.insert(shader.id()).second, "Duplicate variant ID");
#ifdef BOREAL_COOKED_PERMUTATIONS
		const auto data = cookedPermutation(shader.id());
		check(data.empty() == shader.developmentOnly(), "Incorrect Deploy permutation coverage");
		if (!data.empty())
		{
			const std::string_view bytes(reinterpret_cast<const char*>(data.data()), data.size());
			checkCookedContainer(bytes);
			check(blobs.emplace(bytes, data.data()).first->second == data.data(), "Identical bytecode stored more than once");
		}
#endif
		auto reordered = shader;
		std::ranges::reverse(reordered.defines);
		if (!reordered.defines.empty())
		{
			reordered.defines.push_back(reordered.defines.front());
		}
		check(normalizeDefines(reordered.defines, error) && reordered.id() == shader.id(), "Unstable variant ID");
		check(validatePermutation(reordered, error), "Rejected a registered permutation");
	}

	auto invalid = variants.front();
	invalid.defines = { { L"BOREAL_GPU_GBUFFER", L"1" } };
	check(!validatePermutation(invalid, error) && error.find(L"BOREAL_GPU_GBUFFER") != error.npos, "Batch without instances");
	const auto previous = invalid.id();
	invalid.defines.front().value = L"0";
	check(invalid.id() != previous, "Define value missing from ID");
	invalid.defines.push_back({ L"BOREAL_GPU_GBUFFER", L"1" });
	check(!normalizeDefines(invalid.defines, error), "Conflicting definitions");
	auto alternate = variants.front();
	alternate.profile = L"vs_6_5";
	check(alternate.id() != variants.front().id() && !validatePermutation(alternate, error), "Unregistered profile");
	alternate = variants.front();
	alternate.entry = L"alternateVertex";
	check(alternate.id() != variants.front().id(), "Entry missing from ID");
	alternate.source = L"engine:/missing.hlsl";
	check(!validatePermutation(alternate, error), "Unregistered engine source accepted");
	alternate.source = L"project:/geometry/gbuffer.hlsl";
	check(validatePermutation(alternate, error), "Project shader incorrectly restricted");
	check(!adaptiveDefines(EAdaptiveKernel::kMask, true), "Invalid adaptive kernel");
}

}  // namespace


int main()
{
	try
	{
		run();
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << '\n';
		return 1;
	}
}
