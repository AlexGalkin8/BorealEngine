#pragma once

#include "interface/common.h"
#include "interface/pipelinestatedesc.hpp"
#include "shadercompiler.hpp"

#include <array>
#include <atomic>
#include <mutex>
#include <memory>
#include <unordered_map>
#include <string>
#include <functional>


namespace render {
class IRenderDevice;
class IShaderCompiler;
class IPipelineState;
struct GraphicsPipelineDesc;
struct ComputePipelineDesc;
struct MeshPipelineDesc;
}  // namespace render


namespace render {

class IPipelineStateManager
{
public:
	template<ERenderAPI render_api>
	static std::unique_ptr<IPipelineStateManager> create(IRenderDevice& render_device, const std::filesystem::path& project_shaders);

	IPipelineState* createPipelineState(const GraphicsPipelineDesc& desc);
	IPipelineState* createPipelineState(const ComputePipelineDesc& desc);
	IPipelineState& createPipelineState(const MeshPipelineDesc& desc);

#ifndef BOREAL_DEPLOY
	uint64_t getShaderReloadRevision() const { return shader_reload_revision_.load(); }
#endif

	virtual ~IPipelineStateManager();

protected:
	IPipelineStateManager(IRenderDevice& render_device, std::unique_ptr<IShaderCompiler>&& shader_compiler);

	IRenderDevice& getRenderDevice() { return render_device_; };

	using PipelineStateKey = std::string;

	static PipelineStateKey makePipelineStateKey(const GraphicsPipelineDesc& desc);
	static PipelineStateKey makePipelineStateKey(const ComputePipelineDesc& desc);
	PipelineStateKey makePipelineStateKey(const MeshPipelineDesc& desc);

	GraphicsCompiledShaders compileShaders(const GraphicsPipelineDesc& desc, ShaderCompileOptions options = {});
	ComputeCompiledShaders compileShaders(const ComputePipelineDesc& desc, ShaderCompileOptions options = {});
	MeshCompiledShaders compileMeshShaders(const MeshPipelineDesc& desc);

	virtual std::unique_ptr<IPipelineState> createPipelineStateInternal(const GraphicsPipelineDesc& desc) = 0;
	virtual std::unique_ptr<IPipelineState> createPipelineStateInternal(const ComputePipelineDesc& desc) = 0;
	virtual std::unique_ptr<IPipelineState> createPipelineStateInternal(const MeshPipelineDesc& desc) = 0;

private:
	struct Cache
	{
		struct Bucket
		{
			std::mutex mutex;
			std::unordered_map<PipelineStateKey, std::unique_ptr<IPipelineState>> states;
		};

		std::array<Bucket, 32> buckets;
		std::atomic_uint64_t hits{};
		std::atomic_uint64_t count{};
	};

	template<typename Desc>
	IPipelineState* acquire(const Desc& request, Cache& cache);

	Cache graphics_;
	Cache compute_;

protected:
#ifndef BOREAL_DEPLOY
	std::atomic_uint64_t shader_reload_revision_{};
#endif
	IRenderDevice& render_device_;
	std::unique_ptr<IShaderCompiler> shader_compiler_;
	std::unordered_map<PipelineStateKey, std::unique_ptr<IPipelineState>> mesh_pipeline_state_cache_;
};

}  // namespace render
