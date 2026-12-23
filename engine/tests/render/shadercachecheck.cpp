#include "interface/d3d12/d3d12shadercache.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>


namespace {

namespace fs = std::filesystem;

void check(bool condition, const std::string& message)
{
	if (!condition)
	{
		throw std::runtime_error(message);
	}
}

struct Workspace
{
	const fs::path path = fs::temp_directory_path() /
		(L"Boreal shaders \u0438\u0433\u0440\u0430 " + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()));

	Workspace()
	{
		check(fs::create_directory(path), "Temporary directory already exists");
	}

	~Workspace()
	{
		std::error_code error;
		fs::remove_all(path, error);
	}
};

void run()
{
	using namespace render;
	const Workspace workspace;
	const auto root = workspace.path;
	const auto cache_root = root / L"cache";
	check(!_wputenv_s(L"BOREAL_SHADER_CACHE_DIR", cache_root.c_str()), "Cache root");
	check(!_wputenv_s(L"BOREAL_SHADER_CACHE", L"on"), "Cache mode");
	const auto compiler = root / "compiler";
	const auto validator = root / "validator";
	std::ofstream(compiler) << "compiler-a";
	std::ofstream(validator) << "validator-a";
	fs::path project = root / "original";
	fs::create_directories(project / "nested");
	std::ofstream(project / "test.hlsl") << "source";
	std::ofstream(project / "nested/header.hlsli") << "first";
	std::atomic_int calls = 0;
	const D3D12ShaderCache::Bytecode expected{ 'D', 'X', 'B', 'C', 1, 2, 3 };
	const auto test = [&](int expected_count, bool parallel = false)
	{
		const ShaderSourceResolver resolver({ root, project, {} });
		D3D12ShaderCache cache(resolver, compiler, validator);
		ShaderDependency source;
		std::string text;
		std::string error;
		check(resolver.loadEntry(L"project:/test", source, text, error), error);
		const auto request = [&](bool special)
		{
			const wchar_t* args[] = { source.logical_name.c_str(), L"-T", L"cs_6_6", special ? L"-Od" : L"-O3" };
			ShaderDependencies watched;
			const auto result = cache.getOrCompile(source, args, &watched, [&](ShaderDependencies& deps)
			{
				++calls;
				if (special)
				{
					std::string body;
					std::string diagnostic;
					for (const auto* name : { L"project:/nested/override.hlsli", L"project:/nested/header.hlsli" })
					{
						ShaderDependency include;
						const bool found = resolver.loadInclude(name, include, body, diagnostic);
						deps.push_back(include);
						if (found)
						{
							break;
						}
					}
				}
				return expected;
			});
			return result == expected && (!special || std::ranges::any_of(watched, [&](const auto& dep)
			{
				return dep.fingerprint && dep.path.parent_path() == fs::weakly_canonical(project / "nested");
			}));
		};
		if (parallel)
		{
			std::atomic_int completed = 0;
			{
				std::vector<std::jthread> threads;
				for (int i = 0; i < 8; ++i)
				{
					threads.emplace_back([&] { if (request(false)) { ++completed; } });
				}
			}
			check(completed == 8, "Concurrent lookup");
		}
		check(request(false) && request(true) && request(false), "DXIL or dependency mismatch");
		check(calls == expected_count, "Unexpected compilation count " + std::to_string(calls.load()));
	};

	test(2, true);
	test(2);
	fs::rename(project, root / "relocated");
	project = root / "relocated";
	test(2);
	std::ofstream(project / "nested/header.hlsli") << "other";
	test(3);
	std::ofstream(project / "nested/override.hlsli") << "nearer";
	test(4);
	std::ofstream(project / "nested/header.hlsli") << "no longer selected";
	test(4);
	std::ofstream(project / "test.hlsl") << "edited";
	test(6);
	const auto version = cache_root / "dxil-v1";
	const auto file = fs::directory_iterator(version)->path();
	std::ofstream(file, std::ios::binary | std::ios::trunc) << "corrupt";
	test(7);
	fs::remove(file);
	test(8);
	std::ofstream(compiler) << "compiler-b";
	test(10);
	std::ofstream(validator) << "validator-b";
	test(12);
	_wputenv_s(L"BOREAL_SHADER_CACHE", L"off");
	test(15);
	const auto unrelated = version / "keep.txt";
	std::ofstream(unrelated) << "keep";
	_wputenv_s(L"BOREAL_SHADER_CACHE", L"clear");
	test(17);
	check(fs::exists(unrelated), "Clear removed unrelated data");

	// A header appearing between include requests must never produce reusable mixed bytecode.
	_wputenv_s(L"BOREAL_SHADER_CACHE", L"on");
	const ShaderSourceResolver resolver({ root, project, {} });
	D3D12ShaderCache cache(resolver, compiler, validator);
	ShaderDependency source;
	std::string text, error;
	check(resolver.loadEntry(L"project:/test", source, text, error), error);
	const wchar_t* args[] = { source.logical_name.c_str(), L"-DTEST_UNSTABLE" };
	const auto result = cache.getOrCompile(source, args, nullptr, [&](ShaderDependencies& deps)
	{
		ShaderDependency include;
		check(resolver.loadInclude(L"project:/nested/header.hlsli", include, text, error), error);
		deps.push_back(include);
		include.fingerprint.reset();
		deps.push_back(include);
		return expected;
	});
	check(result.empty(), "Accepted inconsistent include snapshots");
	bool retried = false;
	cache.getOrCompile(source, args, nullptr, [&](ShaderDependencies&)
	{
		retried = true;
		return expected;
	});
	check(retried, "Mixed compilation populated the cache");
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
