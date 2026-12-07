#pragma once

#include "pipelinestatemanager.hpp"

#include <memory>

#ifndef BOREAL_DEPLOY
#include <chrono>
#include <filesystem>
#include <variant>
#endif


namespace render {

class IRenderDevice;
class D3D12RenderDevice;
class D3D12GraphicsPipelineState;
class D3D12ComputePipelineState;


class D3D12PipelineStateManager final : public IPipelineStateManager
{
	friend class IPipelineStateManager;

public:
	~D3D12PipelineStateManager() override = default;

	std::unique_ptr<IPipelineState> createPipelineStateInternal(const GraphicsPipelineDesc& desc) override;
	std::unique_ptr<IPipelineState> createPipelineStateInternal(const ComputePipelineDesc& desc) override;
	std::unique_ptr<IPipelineState> createPipelineStateInternal(const MeshPipelineDesc& desc) override;
#ifndef BOREAL_DEPLOY
	void reloadChangedShaders();
#endif

private:
	D3D12PipelineStateManager(IRenderDevice& render_device, std::unique_ptr<IShaderCompiler>&& shader_compiler);

	D3D12RenderDevice& getRenderDevice();

#ifndef BOREAL_DEPLOY
private:
	using ReloadableState = std::variant<D3D12GraphicsPipelineState*, D3D12ComputePipelineState*>;
	using ShaderDependencies = std::vector<std::filesystem::path>;

	struct ReloadablePipeline
	{
		ReloadableState state;
		ShaderDependencies dependencies;
		bool pending_reload = false;
	};

	void registerPipeline(ReloadableState pipeline, ShaderDependencies dependencies);
	void watchDependencies(ShaderDependencies& dependencies);

private:
	std::vector<ReloadablePipeline> reloadable_pipelines_;
	std::unordered_map<std::filesystem::path, std::filesystem::file_time_type> shader_timestamps_;
	std::chrono::steady_clock::time_point next_shader_poll_;
#endif
};

}  // namespace render
