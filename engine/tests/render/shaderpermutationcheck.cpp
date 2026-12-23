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
	}
	check(sources.size() == 62 && variants.size() == 227, "Unexpected shader registry coverage");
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
