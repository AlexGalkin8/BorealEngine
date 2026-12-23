#include "pipelinestatemanager.hpp"
#include "interface/renderdevice.h"
#include "interface/pipelinestate.hpp"
#include "interface/shader.hpp"
#include "shadercompiler.hpp"
#include "interface/d3d12/d3d12shadercompiler.hpp"
#include "interface/d3d12/d3d12pipelinestatemanager.hpp"

#include <engine/core/utility/log.h>

#include <optional>
#include <sstream>


namespace render {

static EShaderType translateShaderStageToShaderType(EGraphicsShaderStage stage)
{
	switch (stage)
	{
		case EGraphicsShaderStage::kVertex:   return EShaderType::kVertex;
		case EGraphicsShaderStage::kPixel:    return EShaderType::kPixel;
		case EGraphicsShaderStage::kDomain:   return EShaderType::kDomain;
		case EGraphicsShaderStage::kHull:     return EShaderType::kHull;
		case EGraphicsShaderStage::kGeometry: return EShaderType::kGeometry;
		default:                              return EShaderType::kVertex; // Default to vertex shader for unknown stages
	}
}


static EShaderType translateShaderStageToShaderType(EComputeShaderStage stage)
{
	return EShaderType::kCompute;
}


static EShaderType translateShaderStageToShaderType(EMeshShaderStage stage)
{
	switch (stage)
	{
		case EMeshShaderStage::kAmplification: return EShaderType::kAmplification;
		case EMeshShaderStage::kMesh:          return EShaderType::kMesh;
		case EMeshShaderStage::kPixel:         return EShaderType::kPixel;
		default:                               return EShaderType::kMesh;
	}
}


static const wchar_t* translateShaderStageToShaderEntryPoint(EGraphicsShaderStage stage)
{
	switch (stage)
	{
		case EGraphicsShaderStage::kVertex:   return L"vertexShader";
		case EGraphicsShaderStage::kPixel:    return L"pixelShader";
		case EGraphicsShaderStage::kDomain:   return L"domainShader";
		case EGraphicsShaderStage::kHull:     return L"hullShader";
		case EGraphicsShaderStage::kGeometry: return L"geometryShader";
		default:                              return L"vertexShader";
	}
}


template<ERenderAPI>
std::unique_ptr<IPipelineStateManager> IPipelineStateManager::create(IRenderDevice&, const std::filesystem::path&) = delete;


template<>
std::unique_ptr<IPipelineStateManager> IPipelineStateManager::create<ERenderAPI::kD3D12>(
	IRenderDevice& render_device, const std::filesystem::path& project_shaders)
{
#ifdef BOREAL_DEPLOY
	std::unique_ptr<IShaderCompiler> shader_compiler = D3D12ShaderCompiler::create(false, project_shaders);
#else
	std::unique_ptr<IShaderCompiler> shader_compiler = D3D12ShaderCompiler::create(true, project_shaders);
#endif
	ASSERT_MSG_RETURN_NULL(shader_compiler, "Failed to initialize the D3D12 shader compiler");
	return std::unique_ptr<D3D12PipelineStateManager>(new D3D12PipelineStateManager(render_device, std::move(shader_compiler)));
}


template<typename Desc>
static bool normalizePipeline(const Desc& request, std::optional<Desc>& canonical)
{
	// Canonicalize before looking up a PSO, including requests that bypass ShaderState::addDefine.
	const auto& defines = request.shader_state.defines;
	if (!defines.empty())
	{
		auto normalized = defines;
		std::wstring error;
		if (!normalizeDefines(normalized, error))
		{
			LOG_ERROR("Render", "{}: {}", request.shader_state.shader_name, utility::translateWStringToString(error));
			return false;
		}
		if (normalized != defines)
		{
			canonical.emplace(request);
			canonical->shader_state.defines = std::move(normalized);
		}
	}
	return true;
}


template<typename Desc>
IPipelineState* IPipelineStateManager::acquire(const Desc& request, Cache& cache)
{
	std::optional<Desc> canonical;
	if (!normalizePipeline(request, canonical))
	{
		return nullptr;
	}
	const auto& desc = canonical ? *canonical : request;
	auto key = makePipelineStateKey(desc);
	// Hold only the key's bucket across compilation so duplicate requests share a single PSO.
	auto& bucket = cache.buckets[std::hash<PipelineStateKey>{}(key) % cache.buckets.size()];
	std::lock_guard lock(bucket.mutex);
	if (const auto it = bucket.states.find(key); it != bucket.states.end())
	{
		++cache.hits;
		return it->second.get();
	}

	auto state = createPipelineStateInternal(desc);
	if (!state)
	{
		LOG_ERROR("Render", "Failed to create pipeline state for shader '{}'.", desc.shader_state.shader_name);
		return nullptr;
	}
	++cache.count;
	return bucket.states.emplace(std::move(key), std::move(state)).first->second.get();
}


IPipelineState* IPipelineStateManager::createPipelineState(const GraphicsPipelineDesc& request)
{
	return acquire(request, graphics_);
}


IPipelineState* IPipelineStateManager::createPipelineState(const ComputePipelineDesc& request)
{
	return acquire(request, compute_);
}


IPipelineState& IPipelineStateManager::createPipelineState(const MeshPipelineDesc& desc)
{
	// TODO: Implement mesh pipeline state creation
	throw std::runtime_error("MeshPipelineState creation not yet implemented");
}


IPipelineStateManager::~IPipelineStateManager()
{
	LOG_INFO("PSO", "In-process graphics={} hits={} compute={} hits={}", graphics_.count.load(),
		graphics_.hits.load(), compute_.count.load(), compute_.hits.load());
}


IPipelineStateManager::IPipelineStateManager(IRenderDevice& render_device, std::unique_ptr<IShaderCompiler>&& shader_compiler)
	: render_device_(render_device)
	, shader_compiler_(std::move(shader_compiler))

{
}


static void appendShaderKey(std::ostringstream& key, const ShaderState& shader)
{
	key << shader.shader_name.size() << ':' << shader.shader_name << shader.defines.size() << ':';
	for (const auto& define : shader.defines)
	{
		const auto name = utility::translateWStringToString(define.name);
		const auto value = utility::translateWStringToString(define.value);
		key << name.size() << ':' << name << value.size() << ':' << value;
	}
}


IPipelineStateManager::PipelineStateKey IPipelineStateManager::makePipelineStateKey(const GraphicsPipelineDesc& desc)
{
	std::ostringstream oss;

	appendShaderKey(oss, desc.shader_state);
	oss << static_cast<uint32_t>(desc.shader_state.shader_stages) << '|';
	oss << desc.indirect_draw_index_root_parameter << '|' << desc.indirect_draw_index_root_offset << '|';

	// Input layout
	oss << static_cast<uint32_t>(desc.input_layout_state.topology) << '|';
	for (const auto& attr : desc.input_layout_state.vertex_attributes)
	{
		oss << static_cast<uint32_t>(attr.semantic.type) << ':' << attr.semantic.index << ':';
		oss << static_cast<uint32_t>(attr.format) << ':' << attr.input_slot << ':' << attr.aligned_byte_offset << ';';
	}
	oss << '|';

	// Rasterizer
	oss << static_cast<uint32_t>(desc.rasterizer_state.fill_mode) << ':' << static_cast<uint32_t>(desc.rasterizer_state.cull_mode)
		<< ':' << (desc.rasterizer_state.depth_clip_enable ? '1' : '0')
		<< ':' << (desc.rasterizer_state.front_counter_clockwise ? '1' : '0') << '|';

	// Output merger / render targets
	oss << desc.output_merger_state.independent_blend_enable << '|' << desc.output_merger_state.render_target_count << '|';
	for (uint32_t i = 0; i < desc.output_merger_state.render_target_count; ++i)
	{
		const auto& rt = desc.output_merger_state.render_targets[i];
		oss << static_cast<uint32_t>(rt.format) << ':' << static_cast<uint32_t>(rt.blend) << ';';
	}
	oss << '|';

	// Depth stencil
	oss << static_cast<uint32_t>(desc.output_merger_state.depth_stencil.format) << ':'
		<< (desc.output_merger_state.depth_stencil.depth_enable ? '1' : '0') << ':'
		<< (desc.output_merger_state.depth_stencil.depth_write ? '1' : '0') << ':'
		<< static_cast<uint32_t>(desc.output_merger_state.depth_stencil.depth_func) << ':'
		<< (desc.output_merger_state.depth_stencil.stencil_enable ? '1' : '0');

	oss << '|' << desc.resource_layout_state.makeKey();

	return oss.str();
}


IPipelineStateManager::PipelineStateKey IPipelineStateManager::makePipelineStateKey(const ComputePipelineDesc& desc)
{
	std::ostringstream key;
	appendShaderKey(key, desc.shader_state);
	key << desc.shader_bytecode.size() << ':';
	if (!desc.shader_bytecode.empty())
	{
		key.write(reinterpret_cast<const char*>(desc.shader_bytecode.data()), desc.shader_bytecode.size());
	}
	key << desc.resource_layout_state.makeKey();
	return key.str();
}


GraphicsCompiledShaders IPipelineStateManager::compileShaders(const GraphicsPipelineDesc& desc, ShaderCompileOptions options)
{
	ASSERT_MSG_RETURN_EMPTY(!desc.shader_state.shader_name.empty(), "Shader name is required for creating graphics pipeline state");

	GraphicsCompiledShaders compiled_shaders = {};

	const EGraphicsShaderStage shader_stages = desc.shader_state.shader_stages;
	ASSERT_MSG_RETURN_EMPTY((shader_stages & EGraphicsShaderStage::kVertex) != EGraphicsShaderStage::kNone,
		"Vertex shader stage is required for creating graphics pipeline state. Shader name=%s", desc.shader_state.shader_name.c_str());

	compiled_shaders.vertex_shader = shader_compiler_->compile(
		translateShaderStageToShaderType(EGraphicsShaderStage::kVertex),
		desc.shader_state.shader_name,
		translateShaderStageToShaderEntryPoint(EGraphicsShaderStage::kVertex),
		desc.shader_state.defines, options);

	if ((shader_stages & EGraphicsShaderStage::kPixel) != EGraphicsShaderStage::kNone)
	{
		compiled_shaders.pixel_shader = shader_compiler_->compile(
			translateShaderStageToShaderType(EGraphicsShaderStage::kPixel),
			desc.shader_state.shader_name,
			translateShaderStageToShaderEntryPoint(EGraphicsShaderStage::kPixel),
			desc.shader_state.defines, options);
	}

	if ((shader_stages & EGraphicsShaderStage::kHull) != EGraphicsShaderStage::kNone &&
		(shader_stages & EGraphicsShaderStage::kDomain) != EGraphicsShaderStage::kNone)
	{
		compiled_shaders.hull_shader = shader_compiler_->compile(
			translateShaderStageToShaderType(EGraphicsShaderStage::kHull),
			desc.shader_state.shader_name,
			translateShaderStageToShaderEntryPoint(EGraphicsShaderStage::kHull),
			desc.shader_state.defines, options);

		compiled_shaders.domain_shader = shader_compiler_->compile(
			translateShaderStageToShaderType(EGraphicsShaderStage::kDomain),
			desc.shader_state.shader_name,
			translateShaderStageToShaderEntryPoint(EGraphicsShaderStage::kDomain),
			desc.shader_state.defines, options);
	}

	if ((shader_stages & EGraphicsShaderStage::kGeometry) != EGraphicsShaderStage::kNone)
	{
		compiled_shaders.geometry_shader = shader_compiler_->compile(
			translateShaderStageToShaderType(EGraphicsShaderStage::kGeometry),
			desc.shader_state.shader_name,
			translateShaderStageToShaderEntryPoint(EGraphicsShaderStage::kGeometry),
			desc.shader_state.defines, options);
	}

	return compiled_shaders;
}


ComputeCompiledShaders IPipelineStateManager::compileShaders(const ComputePipelineDesc& desc, ShaderCompileOptions options)
{
	ComputeCompiledShaders compiled_shaders = {};
	if (!desc.shader_bytecode.empty())
	{
		compiled_shaders.compute_shader = std::make_unique<IShader>(std::vector<uint8_t>(desc.shader_bytecode));
		return compiled_shaders;
	}
	compiled_shaders.compute_shader = shader_compiler_->compile(
		translateShaderStageToShaderType(EComputeShaderStage::kCompute),
		desc.shader_state.shader_name,
		L"computeShader",
		desc.shader_state.defines, options);
	return compiled_shaders;
}


MeshCompiledShaders IPipelineStateManager::compileMeshShaders(const MeshPipelineDesc& desc)
{
	MeshCompiledShaders compiled_shaders = {};
	ASSERT_FAIL("Mesh shader compilation not yet implemented");
	return compiled_shaders;
}

}  // namespace render
