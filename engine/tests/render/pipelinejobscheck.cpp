#include <engine/render/interface/renderdevice.h>

#include "interface/d3d12/d3d12pipelinestate.hpp"
#include "pipelinejobs.hpp"
#include "pipelinestatemanager.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <latch>
#include <thread>


namespace {

struct ShaderDirectory
{
	std::filesystem::path path;

	~ShaderDirectory()
	{
		std::error_code error;
		std::filesystem::remove(path / "jobs.hlsl", error);
		std::filesystem::remove(path, error);
	}

	bool write(std::string_view body) const
	{
		std::ofstream file(path / "jobs.hlsl");
		file << "[numthreads(1, 1, 1)] void computeShader() {}\n" << body;
		file.close();
		return file.good();
	}
};


void reload(render::IRenderDevice& device)
{
	device.reloadChangedShaders();
	while (device.pollShaderReload())
	{
		std::this_thread::yield();
	}
}

}  // namespace


int main()
{
	const auto path = std::filesystem::temp_directory_path() /
		("boreal-pipeline-jobs-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	if (!std::filesystem::create_directory(path))
	{
		return 1;
	}
	ShaderDirectory shaders{ path };
	auto workers = core::JobManager::create(4);
	if (!workers || !shaders.write("// initial"))
	{
		return 2;
	}

	{
		auto single = core::JobManager::create(1);
		bool completed = false;
		bool inline_completion = false;
		auto outer = single->schedule("Outer", [&]
		{
			render::PipelineJobs nested(single.get());
			nested.schedule("Nested", [&] { completed = true; });
			nested.wait();
			inline_completion = completed;
		});
		outer.wait();
		if (!inline_completion)
		{
			return 9;
		}
	}

	render::IRenderDevice::CreationDesc config{};
	config.pipeline_jobs = workers.get();
	config.project_shader_directory = shaders.path;
	auto device = render::IRenderDevice::create<render::ERenderAPI::kD3D12>(config);
	if (!device)
	{
		return 3;
	}

	render::ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "project:/jobs.hlsl";
	std::array<render::IPipelineState*, 8> states{};
	{
		render::PipelineJobs jobs(workers.get());
		for (size_t i = 0; i < states.size(); ++i)
		{
			jobs.schedule("Duplicate PSO", [&, i] { states[i] = device->getPipelineStateManager().createPipelineState(desc); });
		}
	}
	if (!states.front() || !std::ranges::all_of(states, [&](auto* state) { return state == states.front(); }))
	{
		return 4;
	}

	auto* pipeline = static_cast<render::D3D12ComputePipelineState*>(states.front());
	const auto* initial = pipeline->getPipelineState();
	if (!shaders.write("#error expected failure"))
	{
		return 5;
	}
	reload(*device);
	if (pipeline->getPipelineState() != initial || !shaders.write("// recovered"))
	{
		return 6;
	}
	reload(*device);
	if (pipeline->getPipelineState() == initial || device->getPipelineStateManager().createPipelineState(desc) != pipeline)
	{
		return 7;
	}

	// Hold every worker so the edit occurs after the request snapshot but before compilation.
	const auto* recovered = pipeline->getPipelineState();
	if (!shaders.write("// queued"))
	{
		return 10;
	}
	std::latch busy(4), resume(1);
	for (int i = 0; i < 4; ++i)
	{
		workers->schedule("Hold shader worker", [&]
		{
			busy.count_down();
			resume.wait();
		});
	}
	busy.wait();
	device->reloadChangedShaders();
	const bool changed = shaders.write("// edited again");
	resume.count_down();
	while (device->pollShaderReload())
	{
		std::this_thread::yield();
	}
	if (!changed || pipeline->getPipelineState() != recovered)
	{
		return 11;
	}
	reload(*device);
	if (pipeline->getPipelineState() == recovered)
	{
		return 12;
	}

	// Destroy the device while the scheduler is still alive, without polling the last request.
	if (!shaders.write("// teardown"))
	{
		return 8;
	}
	device->reloadChangedShaders();
	device.reset();
	std::cout << "Pipeline jobs check passed\n";
	return 0;
}
