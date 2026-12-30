#include <engine/render/interface/renderdevice.h>

#include "interface/d3d12/d3d12pipelinestate.hpp"
#include "interface/d3d12/d3d12pipelinestatemanager.hpp"
#include "interface/d3d12/d3d12renderdevice.hpp"
#include "interface/d3d12/radeonrayscompaction.hpp"
#include "interface/d3d12/radeonraysresources.hpp"
#include "pipelinejobs.hpp"
#include "pipelinestatemanager.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <latch>
#include <memory>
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


bool checkDependencies()
{
	const render::ShaderDependency source{ L"project:/jobs.hlsl", L"jobs.hlsl", 1 };
	const render::ShaderDependency header{ L"project:/common.hlsli", L"common.hlsli", 2 };
	render::ShaderDependencies stages{ source, header, source, header };
	if (!render::internal::normalizePipelineDependencies(stages) || stages.size() != 2) return false;

	stages.push_back(source);
	stages.back().fingerprint = 3;
	if (render::internal::normalizePipelineDependencies(stages)) return false;

	stages = { source, header, header };
	stages.back().fingerprint.reset();
	return !render::internal::normalizePipelineDependencies(stages);
}


void finishReload(render::IRenderDevice& device)
{
	while (device.pollShaderReload())
	{
		std::this_thread::yield();
	}
}


void reload(render::IRenderDevice& device)
{
	device.reloadChangedShaders();
	finishReload(device);
}


bool checkCompactionRetry(render::IRenderDevice& device)
{
	using namespace render;
	// Fail the indexed and scatter variants independently without editing the engine shader tree.
	struct Pipelines final : IPipelineStateManager
	{
		explicit Pipelines(IRenderDevice& device) : IPipelineStateManager(device, nullptr) {}
		void advanceRevision() { ++shader_reload_revision_; }

		std::unique_ptr<IPipelineState> createPipelineStateInternal(const ComputePipelineDesc& desc) override
		{
			struct State final : IPipelineState
			{
				State() : IPipelineState(EPipelineType::kCompute) {}
				void setGpuDebugName() override {}
			};
			++attempts;
			const auto& defines = desc.shader_state.defines;
			if (!defines.empty() && defines.front().name == L"RAY_COMPACT_INDICES" && !indices_ready) return nullptr;
			if (!defines.empty() && defines.front().name == L"RAY_COMPACT_SCATTER" && !scatter_ready) return nullptr;
			return std::make_unique<State>();
		}

		std::unique_ptr<IPipelineState> createPipelineStateInternal(const GraphicsPipelineDesc&) override { return nullptr; }
		std::unique_ptr<IPipelineState> createPipelineStateInternal(const MeshPipelineDesc&) override { return nullptr; }

		int attempts = 0;
		bool indices_ready = false;
		bool scatter_ready = false;
	};

	Pipelines pipelines(device);
	RadeonRaysResources buffers(static_cast<D3D12RenderDevice&>(device));
	RadeonRaysCompaction compaction(pipelines, buffers);
	if (compaction.prepareIndices(16) || compaction.prepare(16) || pipelines.attempts != 3) return false;
	pipelines.indices_ready = true;
	if (compaction.prepareIndices(16) || compaction.prepare(16) || pipelines.attempts != 3) return false;
	pipelines.advanceRevision();
	if (compaction.prepare(16) || !compaction.prepareIndices(16) || pipelines.attempts != 5) return false;
	pipelines.scatter_ready = true;
	if (compaction.prepare(16) || pipelines.attempts != 5) return false;
	pipelines.advanceRevision();
	return compaction.prepareIndices(16) && compaction.prepare(16) && pipelines.attempts == 6;
}

}  // namespace


int main()
{
	if (!checkDependencies()) return 17;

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
	if (!checkCompactionRetry(*device)) return 22;

	render::ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "project:/jobs.hlsl";
	auto& pipelines = device->getPipelineStateManager();
	// A cold failure has no wrapper in the reload registry. A clean request must still allow one retry.
	const auto initial_revision = pipelines.getShaderReloadRevision();
	if (!shaders.write("#error cold failure") || pipelines.createPipelineState(desc) || !shaders.write("// initial"))
	{
		return 13;
	}
	reload(*device);
	const auto retry_revision = pipelines.getShaderReloadRevision();
	if (retry_revision != initial_revision + 1)
	{
		return 14;
	}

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
	if (pipelines.getShaderReloadRevision() != retry_revision || pipeline->getPipelineState() != initial || !shaders.write("// recovered"))
	{
		return 6;
	}
	reload(*device);
	const auto recovered_revision = pipelines.getShaderReloadRevision();
	if (recovered_revision != retry_revision + 1 || pipeline->getPipelineState() == initial || pipelines.createPipelineState(desc) != pipeline)
	{
		return 7;
	}

	// Hold every worker so the edit occurs after the request snapshot but before compilation.
	const auto* recovered = pipeline->getPipelineState();
	if (!shaders.write("// queued"))
	{
		return 10;
	}
	const auto queue_reload = [&](auto on_queued)
	{
		std::latch busy(4), resume(1);
		std::array<core::JobHandle, 4> holds;
		for (auto& hold : holds)
		{
			hold = workers->schedule("Hold shader worker", [&]
			{
				busy.count_down();
				resume.wait();
			});
		}
		busy.wait();
		device->reloadChangedShaders();
		on_queued();
		resume.count_down();
		for (auto& hold : holds) hold.wait();
	};
	bool changed = false;
	queue_reload([&] { changed = shaders.write("// edited again"); });
	finishReload(*device);
	if (!changed || pipelines.getShaderReloadRevision() != recovered_revision || pipeline->getPipelineState() != recovered)
	{
		return 11;
	}
	reload(*device);
	if (pipelines.getShaderReloadRevision() != recovered_revision + 1 || pipeline->getPipelineState() == recovered)
	{
		return 12;
	}

	// A repeated request owns the snapshot taken at the second click, even while the first batch is still queued.
	const auto before_repeat = pipelines.getShaderReloadRevision();
	const auto* previous = pipeline->getPipelineState();
	if (!shaders.write("// first request")) return 18;
	queue_reload([&]
	{
		changed = shaders.write("// second request");
		device->reloadChangedShaders();
		changed = changed && shaders.write("// unrequested edit");
	});
	finishReload(*device);
	if (!changed || pipelines.getShaderReloadRevision() != before_repeat || pipeline->getPipelineState() != previous) return 19;

	// A stable second request publishes exactly once. Repeating it without changes should keep the native PSO.
	queue_reload([&]
	{
		changed = shaders.write("// final request");
		device->reloadChangedShaders();
	});
	finishReload(*device);
	if (!changed || pipelines.getShaderReloadRevision() != before_repeat + 1 || pipeline->getPipelineState() == previous) return 20;
	const auto* latest = pipeline->getPipelineState();
	reload(*device);
	if (pipeline->getPipelineState() != latest) return 21;

	// Discarding a batch must leave the live pipeline intact and allow a retry of the same edit.
	const auto before_cancel = pipelines.getShaderReloadRevision();
	const auto active = pipeline->getPipelineState();
	if (!shaders.write("// cancelled"))
	{
		return 14;
	}
	queue_reload([] {});
	device->cancelShaderReload();
	device->cancelShaderReload();
	if (device->pollShaderReload() || pipelines.getShaderReloadRevision() != before_cancel || pipeline->getPipelineState() != active)
	{
		return 15;
	}
	reload(*device);
	if (pipelines.getShaderReloadRevision() != before_cancel + 1 || pipeline->getPipelineState() == active)
	{
		return 16;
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
