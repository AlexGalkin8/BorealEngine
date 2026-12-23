#include "d3d12pipelinestatemanager.hpp"
#include "d3d12pipelinestate.hpp"
#include "d3d12renderdevice.hpp"

#ifndef BOREAL_DEPLOY
#include "d3d12shadercompiler.hpp"

#include <engine/core/utility/log.h>

#include <algorithm>
#include <type_traits>
#include <unordered_set>
#endif


namespace render {

std::unique_ptr<IPipelineState> D3D12PipelineStateManager::createPipelineStateInternal(const GraphicsPipelineDesc& desc)
{
	ShaderCompileOptions options;
#ifndef BOREAL_DEPLOY
	ShaderDependencies dependencies;
	options.dependencies = &dependencies;
#endif
	std::unique_ptr<D3D12GraphicsPipelineState> pipeline =
		D3D12GraphicsPipelineState::create(getRenderDevice().getD3D12Device(), desc, compileShaders(desc, options));
#ifndef BOREAL_DEPLOY
	if (pipeline)
	{
		registerPipeline(pipeline.get(), std::move(dependencies));
	}
#endif
	return pipeline;
}


std::unique_ptr<IPipelineState> D3D12PipelineStateManager::createPipelineStateInternal(const ComputePipelineDesc& desc)
{
	ShaderCompileOptions options;
#ifndef BOREAL_DEPLOY
	ShaderDependencies dependencies;
	options.dependencies = &dependencies;
#endif
	std::unique_ptr<D3D12ComputePipelineState> pipeline =
		D3D12ComputePipelineState::create(getRenderDevice().getD3D12Device(), desc, compileShaders(desc, options));
#ifndef BOREAL_DEPLOY
	if (pipeline && desc.shader_bytecode.empty())
	{
		registerPipeline(pipeline.get(), std::move(dependencies));
	}
#endif
	return pipeline;
}


std::unique_ptr<IPipelineState> D3D12PipelineStateManager::createPipelineStateInternal(const MeshPipelineDesc& desc)
{
	return D3D12MeshPipelineState::create(getRenderDevice().getD3D12Device(), desc, compileMeshShaders(desc));
}


#ifndef BOREAL_DEPLOY
static std::filesystem::file_time_type readShaderTimestamp(const std::filesystem::path& path)
{
	std::error_code error;
	return std::filesystem::last_write_time(path, error);
}


void D3D12PipelineStateManager::reloadChangedShaders()
{
	// Do not consume pending source edits while the running CPU contract is out of date.
	if (!D3D12ShaderCompiler::canReloadShaders())
	{
		return;
	}

	std::unordered_set<std::filesystem::path> changed_files;
	for (auto& [path, timestamp] : shader_timestamps_)
	{
		const std::filesystem::file_time_type current = readShaderTimestamp(path);
		if (timestamp != current)
		{
			timestamp = current;
			changed_files.insert(path);
		}
	}
	if (changed_files.empty())
	{
		LOG_INFO("ShaderReload", "No shader source changes detected.");
		return;
	}

	for (ReloadablePipeline& pipeline : reloadable_pipelines_)
	{
		pipeline.pending_reload |= std::ranges::any_of(pipeline.dependencies, [&changed_files](const std::filesystem::path& path)
		{
			return changed_files.contains(path);
		});
	}

	struct Replacement
	{
		ReloadablePipeline& active;
		std::unique_ptr<IPipelineState> state;
		ShaderDependencies dependencies;
	};
	std::vector<Replacement> replacements;
	for (ReloadablePipeline& pipeline : reloadable_pipelines_)
	{
		if (!pipeline.pending_reload)
		{
			continue;
		}

		ShaderDependencies dependencies;
		const ShaderCompileOptions options = { true, &dependencies };
		std::unique_ptr<IPipelineState> candidate = std::visit([&](const auto* active) -> std::unique_ptr<IPipelineState>
		{
			using Pipeline = std::remove_cvref_t<decltype(*active)>;
			const auto& desc = active->getDesc();
			return Pipeline::create(getRenderDevice().getD3D12Device(), desc, compileShaders(desc, options), true);
		}, pipeline.state);

		// Watch attempted includes so creating a missing include can recover a failed reload.
		pipeline.dependencies.insert(pipeline.dependencies.end(), dependencies.begin(), dependencies.end());
		watchDependencies(pipeline.dependencies);
		if (!candidate)
		{
			const std::string& source = std::visit([](const auto* active) -> const std::string&
			{
				return active->getDesc().shader_state.shader_name;
			}, pipeline.state);
			LOG_ERROR("ShaderReload", "Reload failed for '{}'. Previous pipelines remain active.", source);
			return;
		}
		replacements.push_back({ pipeline, std::move(candidate), std::move(dependencies) });
	}
	if (replacements.empty())
	{
		return;
	}

	// Calls occur between frames, after recording and submission have finished on the render owner.
	getRenderDevice().waitGpuIdle();
	for (Replacement& replacement : replacements)
	{
		std::visit([&replacement](auto* active)
		{
			using Pipeline = std::remove_pointer_t<decltype(active)>;
			active->swapNativeState(static_cast<Pipeline&>(*replacement.state));
			active->setName(active->getName());
		}, replacement.active.state);
		replacement.active.dependencies = std::move(replacement.dependencies);
		watchDependencies(replacement.active.dependencies);
		replacement.active.pending_reload = false;
	}

	std::unordered_set<std::filesystem::path> active_files;
	for (const ReloadablePipeline& pipeline : reloadable_pipelines_)
	{
		active_files.insert(pipeline.dependencies.begin(), pipeline.dependencies.end());
	}
	std::erase_if(shader_timestamps_, [&active_files](const auto& entry) { return !active_files.contains(entry.first); });
	LOG_INFO("ShaderReload", "Reloaded {} shader pipeline(s).", replacements.size());
}
#endif


D3D12PipelineStateManager::D3D12PipelineStateManager(
	IRenderDevice& render_device, std::unique_ptr<IShaderCompiler>&& shader_compiler)
	: IPipelineStateManager(render_device, std::move(shader_compiler))
{

}


D3D12RenderDevice& D3D12PipelineStateManager::getRenderDevice()
{
	return static_cast<D3D12RenderDevice&>(IPipelineStateManager::getRenderDevice());
}


#ifndef BOREAL_DEPLOY
void D3D12PipelineStateManager::registerPipeline(ReloadableState pipeline, ShaderDependencies dependencies)
{
	watchDependencies(dependencies);
	reloadable_pipelines_.push_back({ pipeline, std::move(dependencies) });
}


void D3D12PipelineStateManager::watchDependencies(ShaderDependencies& dependencies)
{
	std::ranges::sort(dependencies);
	dependencies.erase(std::unique(dependencies.begin(), dependencies.end()), dependencies.end());
	for (const std::filesystem::path& path : dependencies)
	{
		const auto [entry, inserted] = shader_timestamps_.try_emplace(path);
		if (inserted)
		{
			entry->second = readShaderTimestamp(path);
		}
	}
}
#endif

}  // namespace render
