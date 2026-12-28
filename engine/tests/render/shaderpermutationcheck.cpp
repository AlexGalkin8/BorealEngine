#include "shaderpermutation.hpp"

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
	check(sources.size() == 65 && variants.size() == 247, "Unexpected shader registry coverage");
	check(sources.contains(L"engine:/editor/selection.hlsl") && sources.contains(L"engine:/editor/outline.hlsl"),
		"Missing editor selection or outline shaders");
	check(validatePermutation({ L"engine:/geometry/mesh_decals.hlsl", L"vertexShader", L"vs_6_6", {} }, error), "Missing decal VS");
	check(validatePermutation({ L"engine:/geometry/mesh_decals.hlsl", L"pixelShader", L"ps_6_6", {} }, error), "Missing decal PS");
	ShaderPermutation bounce{ L"engine:/lighting/indirect/ray_generation.hlsl", L"computeShader", L"cs_6_6",
		{ { L"SOFTWARE_GI_BOUNCE_RAYS", L"1" }, { L"SOFTWARE_GI_BRDF_BOUNCES", L"1" } } };
	check(validatePermutation(bounce, error), "Missing Full BRDF bounce shader");
	bounce.defines.push_back({ L"SOFTWARE_GI_BRDF_CACHE", L"1" });
	check(validatePermutation(bounce, error), "Missing cached Full BRDF bounce shader");
	bounce.defines.erase(bounce.defines.begin() + 1);
	check(!validatePermutation(bounce, error), "BRDF cache accepted without BRDF sampling");
	for (const auto& shader : variants)
	{
		check(ids.insert(shader.id()).second, "Duplicate variant ID");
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
