#pragma once

#include "pipelinestatemanager.hpp"

#include <memory>

#ifndef BOREAL_DEPLOY
#include <filesystem>
#include <variant>
#endif


namespace render {

class IRenderDevice;
class D3D12RenderDevice;
class D3D12PipelineCache;
class D3D12GraphicsPipelineState;
class D3D12ComputePipelineState;


#ifndef BOREAL_DEPLOY
namespace internal {

bool normalizePipelineDependencies(ShaderDependencies& dependencies);

}  // namespace internal
#endif


class D3D12PipelineStateManager final : public IPipelineStateManager
{
	friend class IPipelineStateManager;

public:
	~D3D12PipelineStateManager() override;

	std::unique_ptr<IPipelineState> createPipelineStateInternal(const GraphicsPipelineDesc& desc) override;
	std::unique_ptr<IPipelineState> createPipelineStateInternal(const ComputePipelineDesc& desc) override;
	std::unique_ptr<IPipelineState> createPipelineStateInternal(const MeshPipelineDesc& desc) override;
#ifndef BOREAL_DEPLOY
	void reloadChangedShaders();
	bool pollShaderReload();
	void cancelShaderReload();
#endif

private:
	D3D12PipelineStateManager(IRenderDevice& render_device, std::unique_ptr<IShaderCompiler>&& shader_compiler);

	D3D12RenderDevice& getRenderDevice();
	std::unique_ptr<D3D12PipelineCache> native_cache_;

#ifndef BOREAL_DEPLOY
private:
	using ReloadableState = std::variant<D3D12GraphicsPipelineState*, D3D12ComputePipelineState*>;

	struct ReloadablePipeline
	{
		ReloadableState state;
		ShaderDependencies dependencies;
		bool pending_reload = false;
	};

	struct ReloadBatch;

	void startReload(std::unique_ptr<ReloadBatch> batch);
	void registerPipeline(ReloadableState pipeline, ShaderDependencies dependencies);

private:
	std::mutex registry_mutex_;
	std::vector<ReloadablePipeline> reloadable_pipelines_;
	std::unique_ptr<ReloadBatch> reload_;
#endif
};

}  // namespace render
