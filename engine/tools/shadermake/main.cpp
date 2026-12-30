#include "shaderpermutation.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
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


// ShaderMake flattens paths and appends an optional define hash to <stem>_<id>_<entry>.
using ShaderFiles = std::multimap<std::wstring, fs::path>;

ShaderFiles indexFiles()
{
	ShaderFiles files;
	for (const auto& file : fs::directory_iterator("dxil"))
	{
		if (file.path().extension() != ".dxil")
		{
			continue;
		}
		auto key = file.path().stem().wstring();
		const auto suffix = key.rfind(L'_');
		if (suffix != key.npos && key.size() - suffix == 9 && key.find_first_not_of(L"0123456789abcdefABCDEF", suffix + 1) == key.npos)
		{
			key.resize(suffix);
		}
		files.emplace(std::move(key), file.path());
	}
	return files;
}


std::string readBytecode(const ShaderFiles& files, const render::ShaderPermutation& shader)
{
	const auto key = std::format(L"{}_{:016x}_{}", fs::path(shader.source).stem().wstring(), shader.id(), shader.entry);
	const auto [first, last] = files.equal_range(key);
	if (first == last || std::next(first) != last)
	{
		throw std::runtime_error(std::format("{} DXIL for {:016x}", first == last ? "Missing" : "Ambiguous", shader.id()));
	}
	std::ifstream input(first->second, std::ios::binary);
	std::string bytes(std::istreambuf_iterator<char>{ input }, {});
	// The DXBC container size follows the magic, 16-byte digest and version.
	uint32_t size = 0;
	if (bytes.size() >= 32)
	{
		std::memcpy(&size, bytes.data() + 24, sizeof(size));
	}
	if (!bytes.starts_with("DXBC") || size != bytes.size() || input.bad())
	{
		throw std::runtime_error("Invalid DXIL in " + first->second.string());
	}
	return bytes;
}


void embed(std::ostream& out, const std::string& bytes, const std::vector<uint64_t>& ids)
{
	for (uint64_t id : ids)
	{
		out << std::format("case 0x{:016x}ull:\n", id);
	}
	out << "{\nstatic constexpr uint8_t data[] = {";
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
		const auto files = pack ? indexFiles() : ShaderFiles{};
		// Different pipeline keys may compile to exactly the same bytes. Keep every lookup ID.
		std::map<std::string, std::vector<uint64_t>> blobs;
		size_t emitted = 0;
		std::set<uint64_t> ids;
		for (const auto& shader : render::registeredPermutations())
		{
			if (!ids.insert(shader.id()).second)
			{
				throw std::runtime_error("Duplicate shader variant ID");
			}
			if (pack)
			{
				auto bytes = readBytecode(files, shader);
				if (shader.developmentOnly())
				{
					continue;
				}
				blobs[std::move(bytes)].push_back(shader.id());
			}
			else
			{
				writeConfig(out, shader);
			}
			++emitted;
		}
		if (pack)
		{
			size_t total_bytes = 0;
			for (const auto& [bytes, aliases] : blobs)
			{
				embed(out, bytes, aliases);
				total_bytes += bytes.size();
			}
			std::cout << blobs.size() << " distinct DXIL blobs (" << total_bytes << " bytes)\n";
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
