#include "shaderpermutation.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>


namespace {

namespace fs = std::filesystem;

void writeConfig(std::ostream& out, const render::ShaderPermutation& shader)
{
	const auto narrow = [](std::wstring_view text)
	{
		if (text.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./") != text.npos)
		{
			throw std::runtime_error("Expected an ASCII shader identifier or relative path");
		}
		std::string result;
		for (const auto c : text)
		{
			result.push_back(static_cast<char>(c));
		}
		return result;
	};
	constexpr std::wstring_view root = L"engine:/";
	if (!shader.source.starts_with(root))
	{
		throw std::runtime_error("Only engine shaders can be embedded in render.lib");
	}
	out << narrow(shader.source.substr(root.size())) << " -T " << narrow(shader.profile.substr(0, 2))
		<< " -m " << narrow(shader.profile.substr(3)) << " -E " << narrow(shader.entry)
		<< std::format(" -s _{:016x}", shader.id());
	for (const auto& define : shader.defines)
	{
		out << " -D " << narrow(define.name) << '=' << narrow(define.value);
	}
	out << '\n';
}


// Compile development variants to validate the complete registry, but keep them out of Deploy.
bool developmentOnly(const render::ShaderPermutation& shader)
{
	if (shader.source.starts_with(L"engine:/debug/") || shader.source.starts_with(L"engine:/editor/") ||
		shader.source == L"engine:/raytracing/ray_trace_stats.hlsl")
	{
		return true;
	}
	return std::ranges::any_of(shader.defines, [](const auto& define)
	{
		return define.name == L"OBJECT_PICKING" || define.name == L"REFLECTION_DEBUG_OUTPUT" ||
			define.name == L"BOREAL_POINT_LIGHT_CULLING_STATS" || define.name == L"TREELET_BUILD_STATS" ||
			define.name == L"WIDE_BUILD_STATS" || define.name == L"RAY_TRACE_SAMPLE_TRAVERSAL";
	});
}


void embed(std::ostream& out, uint64_t id)
{
	const auto suffix = std::format("_{:016x}_", id);
	fs::path path;
	for (const auto& file : fs::directory_iterator("dxil"))
	{
		if (file.path().extension() == ".dxil" && file.path().filename().string().find(suffix) != std::string::npos)
		{
			if (!path.empty())
			{
				throw std::runtime_error("Ambiguous DXIL for " + suffix);
			}
			path = file.path();
		}
	}
	std::ifstream input(path, std::ios::binary);
	const std::string bytes(std::istreambuf_iterator<char>{ input }, {});
	if (!bytes.starts_with("DXBC") || input.bad())
	{
		throw std::runtime_error("Missing or invalid DXIL for " + suffix);
	}
	out << std::format("case 0x{:016x}ull: {{\nstatic constexpr uint8_t data[] = {{", id);
	size_t offset = 0;
	for (unsigned char byte : bytes)
	{
		if (offset++ % 32 == 0)
		{
			out << '\n';
		}
		out << unsigned(byte) << ',';
	}
	out << "\n};\nreturn data;\n}\n";
}

}  // namespace


int main(int argc, char** argv)
{
	try
	{
		const std::string_view mode = argc >= 2 ? argv[1] : "";
		if (mode != "config" && mode != "pack")
		{
			throw std::runtime_error("Usage: BorealPermutations config <sourceDir> | pack");
		}
		const bool pack = mode == "pack";
		if (!pack)
		{
			if (argc != 3)
			{
				throw std::runtime_error("Expected the engine shader directory");
			}
			const auto variants = render::registeredPermutations();
			for (const auto& file : fs::recursive_directory_iterator(argv[2]))
			{
				if (file.path().extension() != ".hlsl")
				{
					continue;
				}
				const auto source = L"engine:/" + fs::relative(file.path(), argv[2]).generic_wstring();
				if (std::ranges::find(variants, source, &render::ShaderPermutation::source) == variants.end())
				{
					throw std::runtime_error("Unregistered shader: " + file.path().string());
				}
			}
		}
		std::ofstream out(pack ? "cooked.tmp" : "permutations.cfg");
		out.exceptions(std::ios::badbit | std::ios::failbit);
		if (pack)
		{
			out << "#pragma once\n#include <cstdint>\n#include <span>\n"
				"namespace render {\ninline std::span<const uint8_t> cookedPermutation(uint64_t id) {\nswitch (id) {\n";
		}
		size_t emitted = 0;
		std::set<uint64_t> ids;
		for (const auto& shader : render::registeredPermutations())
		{
			if (!ids.insert(shader.id()).second)
			{
				throw std::runtime_error("Duplicate shader variant ID");
			}
			if (pack && developmentOnly(shader))
			{
				continue;
			}
			++emitted;
			if (pack)
			{
				embed(out, shader.id());
			}
			else
			{
				writeConfig(out, shader);
			}
		}
		if (pack)
		{
			out << "default: return {};\n}\n}\n}\n";
		}
		out.close();
		std::cout << emitted << " shader variants (" << mode << ")\n";
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << '\n';
		return 1;
	}
}
