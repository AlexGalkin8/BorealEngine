#include "d3d12pipelinestatemanager.hpp"
#include "d3d12pipelinestate.hpp"
#include "d3d12pipelinecache.hpp"
#include "d3d12renderdevice.hpp"

#ifndef BOREAL_DEPLOY
#include "pipelinejobs.hpp"
#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>

#include <algorithm>
#include <type_traits>
#include <unordered_map>
#endif


namespace render {

#ifndef BOREAL_DEPLOY
bool internal::normalizePipelineDependencies(ShaderDependencies& dependencies)
{
	// Each stage reads its own inputs. Never merge two versions of the same source into a single PSO.
	std::ranges::sort(dependencies, {}, &ShaderDependency::path);
	const auto conflict = std::ranges::adjacent_find(dependencies, [](const ShaderDependency& a, const ShaderDependency& b)
	{
		return a.path == b.path && a.fingerprint != b.fingerprint;
	});
	if (conflict != dependencies.end())
	{
		LOG_WARNING("PSO", "Shader dependency '{}' changed between reads. Discarding pipeline.",
			utility::translateWStringToString(conflict->logical_name));
		return false;
	}
	const auto duplicates = std::ranges::unique(dependencies, {}, &ShaderDependency::path);
	dependencies.erase(duplicates.begin(), duplicates.end());
	return true;
}
#endif


std::unique_ptr<IPipelineState> D3D12PipelineStateManager::createPipelineStateInternal(const GraphicsPipelineDesc& desc)
{
	ShaderCompileOptions options;
#ifndef BOREAL_DEPLOY
	ShaderDependencies dependencies;
	options.dependencies = &dependencies;
#endif
	const GraphicsCompiledShaders shaders = compileShaders(desc, options);
#ifndef BOREAL_DEPLOY
	if (!internal::normalizePipelineDependencies(dependencies)) return nullptr;
#endif
	std::unique_ptr<D3D12GraphicsPipelineState> pipeline =
		D3D12GraphicsPipelineState::create(getRenderDevice().getD3D12Device(), *native_cache_, desc, shaders);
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
	const ComputeCompiledShaders shaders = compileShaders(desc, options);
#ifndef BOREAL_DEPLOY
	if (!internal::normalizePipelineDependencies(dependencies)) return nullptr;
#endif
	std::unique_ptr<D3D12ComputePipelineState> pipeline =
		D3D12ComputePipelineState::create(getRenderDevice().getD3D12Device(), *native_cache_, desc, shaders);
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
struct D3D12PipelineStateManager::ReloadBatch
{
	struct Replacement
	{
		size_t index;
		ReloadableState active;
		std::unique_ptr<IPipelineState> state;
		ShaderDependencies dependencies;
	};

	explicit ReloadBatch(core::JobManager* manager) : jobs(manager) {}

	std::vector<Replacement> replacements;
	std::unordered_map<std::filesystem::path, std::optional<uint64_t>> requested;
	std::atomic_size_t next{};
	bool superseded = false;
	std::unique_ptr<ReloadBatch> queued;
	PipelineJobs jobs; // Destroy first to join all workers before releasing their inputs.
};


void D3D12PipelineStateManager::reloadChangedShaders()
{
	if (reload_)
	{
		// Stop claiming work, but keep the running batch alive until its last worker exits.
		reload_->superseded = true;
		reload_->next.store(reload_->replacements.size());
		reload_->queued.reset();
	}
	if (!shader_compiler_->canReloadShaders())
	{
		return;
	}

	std::unique_lock lock(registry_mutex_);
	// The compiled content is the baseline. A failed batch never advances it.
	std::unordered_map<std::filesystem::path, std::optional<uint64_t>> current;
	for (ReloadablePipeline& pipeline : reloadable_pipelines_)
	{
		for (const ShaderDependency& dependency : pipeline.dependencies)
		{
			auto [it, inserted] = current.try_emplace(dependency.path);
			if (inserted)
			{
				it->second = ShaderSourceResolver::fingerprint(dependency.path);
			}
			pipeline.pending_reload |= it->second != dependency.fingerprint;
		}
	}

	auto batch = std::make_unique<ReloadBatch>(getRenderDevice().getPipelineJobs());
	for (size_t i = 0; i < reloadable_pipelines_.size(); ++i)
	{
		const auto& pipeline = reloadable_pipelines_[i];
		if (pipeline.pending_reload)
		{
			// Lazy PSOs may grow the registry while compilation runs. Only wrappers are stable.
			batch->replacements.push_back({ i, pipeline.state, {}, {} });
		}
	}
	lock.unlock();
	batch->requested = std::move(current);
	if (reload_)
	{
		// Capture the most recent request now. A later edit must not become part of it while workers drain.
		reload_->queued = std::move(batch);
		return;
	}
	startReload(std::move(batch));
}


void D3D12PipelineStateManager::startReload(std::unique_ptr<ReloadBatch> batch)
{
	if (batch->replacements.empty())
	{
		// Failed first-time creations have no registered dependencies. Allow lazy passes to retry them too.
		++shader_reload_revision_;
		LOG_INFO("ShaderReload", "No registered shader changes detected.");
		return;
	}

	LOG_INFO("ShaderReload", "Preparing {} pipeline(s).", batch->replacements.size());
	const size_t workers = std::min<size_t>(8, batch->replacements.size());
	for (size_t i = 0; i < workers; ++i)
	{
		batch->jobs.schedule("Shader reload", [this, work = batch.get()]
		{
			for (;;)
			{
				const size_t index = work->next.fetch_add(1);
				if (index >= work->replacements.size())
				{
					return;
				}
				auto& replacement = work->replacements[index];
				const ShaderCompileOptions options = { true, &replacement.dependencies };
				replacement.state = std::visit([&](const auto* active) -> std::unique_ptr<IPipelineState>
				{
					using Pipeline = std::remove_cvref_t<decltype(*active)>;
					const auto& desc = active->getDesc();
					const auto shaders = compileShaders(desc, options);
					if (!internal::normalizePipelineDependencies(replacement.dependencies)) return nullptr;
					return Pipeline::create(getRenderDevice().getD3D12Device(), *native_cache_, desc, shaders, true);
				}, replacement.active);
			}
		});
	}
	reload_ = std::move(batch);
	pollShaderReload();
}


void D3D12PipelineStateManager::cancelShaderReload()
{
	if (!reload_)
	{
		return;
	}

	// Workers already holding an index may finish. Keep their inputs alive until the last worker exits.
	const size_t count = reload_->replacements.size();
	const size_t claimed = reload_->next.exchange(count);
	reload_->jobs.wait();
	reload_.reset();
	LOG_INFO("ShaderReload", "Discarded reload batch. Skipped {} of {} pipeline(s).", count - std::min(claimed, count), count);
}


bool D3D12PipelineStateManager::pollShaderReload()
{
	if (!reload_ || !reload_->jobs.finished())
	{
		return reload_ != nullptr;
	}

	auto batch = std::move(reload_);
	batch->jobs.wait();
	if (batch->superseded)
	{
		if (batch->queued) startReload(std::move(batch->queued));
		return reload_ != nullptr;
	}
	for (const auto& replacement : batch->replacements)
	{
		if (!replacement.state)
		{
			const auto& source = std::visit([](const auto* active) -> const std::string&
			{
				return active->getDesc().shader_state.shader_name;
			}, replacement.active);
			LOG_ERROR("ShaderReload", "Reload failed for '{}'. Previous pipelines remain active.", source);
			return false;
		}
	}

	// A file can change while waiting for the last frame to finish.
	if (!getRenderDevice().waitGpuIdle())
	{
		LOG_ERROR("ShaderReload", "GPU idle wait failed. Previous pipelines remain active.");
		return false;
	}
	if (!shader_compiler_->canReloadShaders())
	{
		return false;
	}
	std::unordered_map<std::filesystem::path, std::optional<uint64_t>> current;
	for (const auto& replacement : batch->replacements)
	{
		for (const auto& dependency : replacement.dependencies)
		{
			auto [it, inserted] = current.try_emplace(dependency.path);
			if (inserted)
			{
				it->second = ShaderSourceResolver::fingerprint(dependency.path);
			}
			// A previously clean pipeline can share this header with a replacement.
			const auto requested = batch->requested.find(dependency.path);
			if (it->second != dependency.fingerprint ||
				(requested != batch->requested.end() && requested->second != dependency.fingerprint))
			{
				LOG_WARNING("ShaderReload", "'{}' changed during compilation. Discarding the batch. Request reload again.",
					utility::translateWStringToString(dependency.logical_name));
				return false;
			}
		}
	}

	std::lock_guard lock(registry_mutex_);
	for (auto& replacement : batch->replacements)
	{
		std::visit([&replacement](auto* active)
		{
			using Pipeline = std::remove_pointer_t<decltype(active)>;
			active->swapNativeState(static_cast<Pipeline&>(*replacement.state));
			active->setName(active->getName());
		}, replacement.active);
		auto& active = reloadable_pipelines_[replacement.index];
		active.dependencies = std::move(replacement.dependencies);
		active.pending_reload = false;
	}

	++shader_reload_revision_;
	LOG_INFO("ShaderReload", "Reloaded {} shader pipeline(s).", batch->replacements.size());
	return false;
}
#endif


D3D12PipelineStateManager::D3D12PipelineStateManager(
	IRenderDevice& render_device, std::unique_ptr<IShaderCompiler>&& shader_compiler)
	: IPipelineStateManager(render_device, std::move(shader_compiler))
	, native_cache_(std::make_unique<D3D12PipelineCache>(*getRenderDevice().getD3D12Device()))
{
}


D3D12PipelineStateManager::~D3D12PipelineStateManager()
{
#ifndef BOREAL_DEPLOY
	cancelShaderReload();
#endif
}


D3D12RenderDevice& D3D12PipelineStateManager::getRenderDevice()
{
	return static_cast<D3D12RenderDevice&>(IPipelineStateManager::getRenderDevice());
}


#ifndef BOREAL_DEPLOY
void D3D12PipelineStateManager::registerPipeline(ReloadableState pipeline, ShaderDependencies dependencies)
{
	std::lock_guard lock(registry_mutex_);
	reloadable_pipelines_.push_back({ pipeline, std::move(dependencies) });
}
#endif

}  // namespace render
