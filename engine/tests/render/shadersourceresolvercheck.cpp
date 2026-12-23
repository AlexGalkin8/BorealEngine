#include "shadersourceresolver.hpp"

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
	const Workspace workspace;
	const auto bin = workspace.path / "bin";
	const auto project = workspace.path / "data/shaders";
	fs::create_directories(workspace.path / "engine/shaders");
	fs::create_directories(bin);
#ifndef BOREAL_DEPLOY
	check(render::ShaderSourceRoots::discover(bin, project).engine == workspace.path / "engine/shaders", "Checkout fallback");
#endif
	fs::create_directories(bin / "shaders/shared");
	fs::create_directories(bin / "shader-includes");
	fs::create_directories(project / "local");
	std::ofstream(bin / "shaders/test.hlsl") << "engine";
	std::ofstream(project / "test.hlsl") << "project";
	std::ofstream(bin / "shader-includes/test.hlsli") << "vendor";
	const auto shared = bin / "shaders/shared/test.hlsli";
	std::ofstream(shared) << "original";

	const render::ShaderSourceResolver resolver(render::ShaderSourceRoots::discover(bin, project));
	render::ShaderDependency file;
	std::string source;
	std::string error;
	check(resolver.resolveEntry(L"engine:/geometry/../absent", file, error) &&
		file.logical_name == L"engine:/absent.hlsl" && file.path.empty() && !file.fingerprint, "Source-free lookup");
	check(!resolver.resolveEntry(L"../escape", file, error), "Source-free root escape");
	check(resolver.loadEntry(L"test", file, source, error) && source == "engine", "Legacy entry");
	check(file.logical_name == L"engine:/test.hlsl", "Canonical entry");
	check(resolver.loadEntry(L"project:/local/../test.hlsl", file, source, error) && source == "project", "Project entry");
	check(resolver.loadInclude(L".\\vendor:.\\test.hlsli", file, source, error) && source == "vendor", "DXC search path");
	check(!resolver.loadInclude(L"project:/local/test.hlsli", file, source, error) && !file.fingerprint, "Missing header");
	check(error.find("project:/local/test.hlsli") != std::string::npos && !file.path.empty(), "Missing header diagnostics");
	std::ofstream(file.path) << "first";
	check(resolver.loadInclude(L"project:/local/test.hlsli", file, source, error), "New header");
	const auto time = fs::last_write_time(file.path);
	std::ofstream(file.path) << "other";
	fs::last_write_time(file.path, time);
	check(resolver.fingerprint(file.path) != file.fingerprint, "Content change without timestamp change");
	for (const auto* invalid : { L"engine:/../test", L"C:/test", L"unknown:/test", L"/absolute", L"project://test" })
	{
		check(!resolver.loadEntry(invalid, file, source, error) && !error.empty(), "Invalid path accepted");
	}
#ifndef BOREAL_DEPLOY
	const auto added = shared.parent_path() / "added.hlsli";
	std::ofstream(added) << "new";
	check(!resolver.changedSharedHeader().empty(), "Added shared header must block reload");
	check(!resolver.loadInclude(L"engine:/shared/added.hlsli", file, source, error), "New shared contract leaked into lazy compilation");
	fs::remove(added);
	check(resolver.changedSharedHeader().empty(), "Restoring shared header set");
	std::ofstream(shared) << "edited";
#ifdef _WIN32
	check(resolver.loadInclude(L"engine:/SHARED/Test.HLSLI", file, source, error) && source == "original", "Shared case alias");
#endif
	check(!resolver.changedSharedHeader().empty(), "Shared header change");
	check(resolver.loadInclude(L"engine:/shared/test.hlsli", file, source, error) && source == "original", "Shared snapshot");
#endif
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
