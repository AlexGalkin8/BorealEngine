#include "d3d12shadercompiler.hpp"
#include "d3d12shadercache.hpp"

#include "interface/shader.hpp"
#include "d3d12common.hpp"
#include <d3d12shader.h>

#ifdef BOREAL_COOKED_PERMUTATIONS
#include "cookedpermutations.hpp"
#endif

#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>

#include <algorithm>
#include <vector>
#include <filesystem>
#include <type_traits>
#include <utility>


namespace render {

static const wchar_t* translateShaderTypeToDxcTargetProfile(EShaderType type)
{
	switch (type)
	{
		case EShaderType::kVertex:        return L"vs_6_6";
		case EShaderType::kPixel:         return L"ps_6_6";
		case EShaderType::kDomain:        return L"ds_6_6";
		case EShaderType::kHull:          return L"hs_6_6";
		case EShaderType::kGeometry:      return L"gs_6_6";
		case EShaderType::kCompute:       return L"cs_6_6";
		case EShaderType::kAmplification: return L"as_6_6";
		case EShaderType::kMesh:          return L"ms_6_6";
		default:                          return L"";
	}

}

static std::string getDxcDiagnostics(IDxcResult* result)
{
	if (result)
	{
		Microsoft::WRL::ComPtr<IDxcBlobEncoding> error_blob;
		if (SUCCEEDED(result->GetErrorBuffer(&error_blob)) && error_blob && error_blob->GetBufferSize() != 0)
		{
			const char* message = static_cast<const char*>(error_blob->GetBufferPointer());
			const size_t size = error_blob->GetBufferSize();
			return std::string(message, message[size - 1] == '\0' ? size - 1 : size);
		}
	}
	return {};
}


class IncludeHandler : public IDxcIncludeHandler
{
public:
	ULONG STDMETHODCALLTYPE AddRef() override
	{
		return ++counter;
	}

	ULONG STDMETHODCALLTYPE Release() override
	{
		return --counter;
	}

	IncludeHandler(IDxcUtils& utils, const ShaderSourceResolver& resolver, ShaderDependencies* dependencies)
		: utils_(utils)
		, resolver_(resolver)
		, dependencies_(dependencies)
	{
	}

	const std::string& attempts() const { return attempts_; }

	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** ppvObject) override
	{
		if (!ppvObject)
		{
			return E_POINTER;
		}
		*ppvObject = nullptr;
		if (iid != __uuidof(IUnknown) && iid != __uuidof(IDxcIncludeHandler))
		{
			return E_NOINTERFACE;
		}
		*ppvObject = static_cast<IDxcIncludeHandler*>(this);
		AddRef();
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE LoadSource(_In_ LPCWSTR pFilename, _COM_Outptr_ IDxcBlob** ppIncludeSource) override
	{
		*ppIncludeSource = nullptr;
		ShaderDependency file;
		std::string shader_source;
		std::string error;
		const bool loaded = resolver_.loadInclude(pFilename, file, shader_source, error);
		if (dependencies_ && !file.path.empty())
		{
			dependencies_->push_back(std::move(file));
		}
		if (!loaded)
		{
			if (!attempts_.ends_with(error))
			{
				attempts_ += "\n" + error;
			}
			return E_FAIL;
		}
		// Misses before a successful fallback remain dependencies, not compiler errors.
		attempts_.clear();
		Microsoft::WRL::ComPtr<IDxcBlobEncoding> include;
		const HRESULT result = utils_.CreateBlob(shader_source.data(), static_cast<UINT32>(shader_source.size()), CP_UTF8, &include);
		*ppIncludeSource = include.Detach();
		return result;
	}

private:
	IDxcUtils& utils_;
	const ShaderSourceResolver& resolver_;
	ShaderDependencies* dependencies_;
	std::string attempts_;
	ULONG counter = 1;
};

struct D3D12ShaderCompiler::DxcState
{
	explicit DxcState(ShaderSourceRoots roots)
		: resolver(std::move(roots))
	{}

	ShaderSourceResolver resolver;
	std::unique_ptr<D3D12ShaderCache> cache;

	struct ModuleDeleter
	{
		void operator()(HMODULE module) const { FreeLibrary(module); }
	};

	// Keep the DLL loaded until the DXC interfaces have been released.
	std::unique_ptr<std::remove_pointer_t<HMODULE>, ModuleDeleter> module;
	DxcCreateInstanceProc create_instance = nullptr;
};


static std::filesystem::path modulePath(HMODULE module)
{
	if (!module)
	{
		return {};
	}
	std::wstring name(32768, L'\0');
	const DWORD length = GetModuleFileNameW(module, name.data(), static_cast<DWORD>(name.size()));
	if (!length || length == name.size())
	{
		return {};
	}
	name.resize(length);
	return name;
}


std::unique_ptr<D3D12ShaderCompiler> D3D12ShaderCompiler::create(bool generate_debug_info, const std::filesystem::path& project_shaders)
{
	auto roots = ShaderSourceRoots::discover(utility::getExecutableDirectory(), project_shaders);
	auto state = std::make_unique<DxcState>(std::move(roots));
#ifdef BOREAL_COOKED_PERMUTATIONS
	std::error_code ec;
	if (!std::filesystem::is_directory(project_shaders, ec) &&
		!std::filesystem::is_directory(std::filesystem::path(utility::getExecutableDirectory()) / L"shader-includes", ec))
	{
		return std::unique_ptr<D3D12ShaderCompiler>(new D3D12ShaderCompiler(std::move(state), generate_debug_info));
	}
#endif
#ifdef BOREAL_DEPLOY
	const std::filesystem::path library = std::filesystem::path(utility::getExecutableDirectory()) / L"dxcompiler.dll";
	state->module.reset(LoadLibraryExW(library.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
#else
	state->module.reset(LoadLibraryW(L"dxcompiler.dll"));
#endif
	if (!state->module)
	{
		const DWORD error = GetLastError();
		LOG_ERROR("DXC", "Could not load dxcompiler.dll (Win32 error {}).", error);
		return nullptr;
	}

	const DxcCreateInstanceProc dxc_create_instance_func =
		reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(state->module.get(), "DxcCreateInstance"));
	if (!dxc_create_instance_func)
	{
		const DWORD error = GetLastError();
		LOG_ERROR("DXC", "dxcompiler.dll does not export DxcCreateInstance (Win32 error {}).", error);
		return nullptr;
	}

	state->create_instance = dxc_create_instance_func;

	const auto compiler_path = modulePath(state->module.get());
	auto validator_path = modulePath(GetModuleHandleW(L"dxil.dll"));
	if (validator_path.empty() && !compiler_path.empty())
	{
		// The Windows SDK compiler loads the side-by-side validator lazily.
		validator_path = compiler_path.parent_path() / L"dxil.dll";
	}
	state->cache = std::make_unique<D3D12ShaderCache>(state->resolver, compiler_path, validator_path);
	return std::unique_ptr<D3D12ShaderCompiler>(new D3D12ShaderCompiler(std::move(state), generate_debug_info));
}


std::unique_ptr<IShader> D3D12ShaderCompiler::compile(
	EShaderType type,
	const std::string& source,
	std::wstring_view entry_point,
	std::span<const ShaderDefine> defines,
	ShaderCompileOptions options) const
{
	std::string error;
	std::unique_ptr<IShader> shader = compileShader(type, source, entry_point, defines, options, error);
	if (!shader)
	{
		std::wstring variant(entry_point);
		variant += L" ";
		variant += translateShaderTypeToDxcTargetProfile(type);
		for (const ShaderDefine& define : defines)
		{
			variant += L" -D" + define.name + L"=" + define.value;
		}
		LOG_ERROR("DXC", "Failed to {} shader '{}' ({}). {}", options.hot_reload ? "reload" : "compile", source,
			utility::translateWStringToString(variant), error);
	}
	return shader;
}


#ifndef BOREAL_DEPLOY
bool D3D12ShaderCompiler::canReloadShaders() const
{
	const auto path = state_->resolver.changedSharedHeader();
	if (path.empty())
	{
		return true;
	}
	LOG_WARNING("ShaderReload", "Shared header '{}' changed. Rebuild and restart, or restore the header.",
		utility::translateWStringToString(path.wstring()));
	return false;
}
#endif


D3D12ShaderCompiler::~D3D12ShaderCompiler() = default;


D3D12ShaderCompiler::D3D12ShaderCompiler(std::unique_ptr<DxcState> state, bool generate_debug_info)
	: IShaderCompiler(generate_debug_info)
	, state_(std::move(state))
{
}


static std::unique_ptr<IShader> buildShader(std::vector<uint8_t> bytes, [[maybe_unused]] const ShaderPermutation& variant,
	[[maybe_unused]] DxcCreateInstanceProc create)
{
	auto shader = std::make_unique<IShader>(std::move(bytes));
#ifdef BOREAL_PROFILING
	auto info = std::make_shared<ShaderDiagnostics>();
	shader->diagnostics = info;
	info->source = utility::translateWStringToString(variant.source);
	info->entry = utility::translateWStringToString(variant.entry);
	info->profile = utility::translateWStringToString(variant.profile);
	for (const auto& define : variant.defines)
		info->defines += utility::translateWStringToString(define.name + L"=" + define.value) + " ";
	info->bytes = shader->getBytecodeSize();
	info->bytecode_id = 14695981039346656037ull;
	for (size_t i = 0; i < info->bytes; ++i)
		info->bytecode_id = (info->bytecode_id ^ shader->getBytecodeData()[i]) * 1099511628211ull;

	Microsoft::WRL::ComPtr<IDxcUtils> utils;
	Microsoft::WRL::ComPtr<ID3D12ShaderReflection> reflection;
	const DxcBuffer buffer{ shader->getBytecodeData(), info->bytes, 0 };
	D3D12_SHADER_DESC desc{};
	if (create && SUCCEEDED(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils))) &&
		SUCCEEDED(utils->CreateReflection(&buffer, IID_PPV_ARGS(&reflection))) && SUCCEEDED(reflection->GetDesc(&desc)))
	{
		info->reflected = true;
		info->instructions = desc.InstructionCount;
		info->resources = desc.BoundResources;
		for (UINT i = 0; i < desc.BoundResources; ++i)
		{
			D3D12_SHADER_INPUT_BIND_DESC slot{};
			if (FAILED(reflection->GetResourceBindingDesc(i, &slot))) continue;
			char prefix = 't';
			switch (slot.Type)
			{
			case D3D_SIT_CBUFFER: prefix = 'b'; break;
			case D3D_SIT_SAMPLER: prefix = 's'; break;
			case D3D_SIT_UAV_RWTYPED:
			case D3D_SIT_UAV_RWSTRUCTURED:
			case D3D_SIT_UAV_RWBYTEADDRESS:
			case D3D_SIT_UAV_APPEND_STRUCTURED:
			case D3D_SIT_UAV_CONSUME_STRUCTURED:
			case D3D_SIT_UAV_RWSTRUCTURED_WITH_COUNTER:
			case D3D_SIT_UAV_FEEDBACKTEXTURE: prefix = 'u'; break;
			}
			const char* kind = prefix == 'b' ? "Constant buffer" : prefix == 's' ? "Sampler" : "Buffer";
			switch (slot.Dimension)
			{
			case D3D_SRV_DIMENSION_TEXTURE1D: kind = "Texture1D"; break;
			case D3D_SRV_DIMENSION_TEXTURE2D: kind = "Texture2D"; break;
			case D3D_SRV_DIMENSION_TEXTURE2DARRAY: kind = "Texture2DArray"; break;
			case D3D_SRV_DIMENSION_TEXTURE3D: kind = "Texture3D"; break;
			case D3D_SRV_DIMENSION_TEXTURECUBE: kind = "TextureCube"; break;
			case D3D_SRV_DIMENSION_TEXTURECUBEARRAY: kind = "TextureCubeArray"; break;
			case D3D_SRV_DIMENSION_TEXTURE2DMS: kind = "Texture2DMS"; break;
			case D3D_SRV_DIMENSION_TEXTURE2DMSARRAY: kind = "Texture2DMSArray"; break;
			case D3D_SRV_DIMENSION_TEXTURE1DARRAY: kind = "Texture1DArray"; break;
			}
			info->slots.push_back({ slot.Name ? slot.Name : "", kind, prefix, slot.BindPoint, slot.Space, slot.BindCount });
		}
		info->constant_buffers = desc.ConstantBuffers;
		info->texture_ops = desc.TextureNormalInstructions + desc.TextureLoadInstructions + desc.TextureCompInstructions +
			desc.TextureBiasInstructions + desc.TextureGradientInstructions;
		info->branches = desc.DynamicFlowControlCount;
		if (variant.profile.starts_with(L"cs_"))
			reflection->GetThreadGroupSize(&info->threads[0], &info->threads[1], &info->threads[2]);
	}
#endif
	return shader;
}


std::unique_ptr<IShader> D3D12ShaderCompiler::compileShader(EShaderType type, const std::string& source, std::wstring_view entry_point,
	std::span<const ShaderDefine> defines, ShaderCompileOptions options, std::string& error) const
{
	if (source.empty() || entry_point.empty())
	{
		error = "Shader source name and entry point must be specified.";
		return nullptr;
	}
	ShaderDependency file;
	const auto name = utility::translateStringToWString(source);
	std::string shader_source;
#ifdef BOREAL_COOKED_PERMUTATIONS
	if (!state_->resolver.resolveEntry(name, file, error))
	{
		return nullptr;
	}
	if (!file.logical_name.starts_with(L"engine:/"))
#endif
	{
		if (!state_->cache)
		{
			error = "Runtime compiler unavailable for " + source;
			return nullptr;
		}
		const bool loaded = state_->resolver.loadEntry(name, file, shader_source, error);
		if (options.dependencies && !file.path.empty())
		{
			options.dependencies->push_back(file);
		}
		if (!loaded)
		{
			return nullptr;
		}
	}
	ShaderPermutation variant{ file.logical_name, std::wstring(entry_point), translateShaderTypeToDxcTargetProfile(type),
		{ defines.begin(), defines.end() } };
	std::wstring diagnostic;
	if (!normalizeDefines(variant.defines, diagnostic) || !validatePermutation(variant, diagnostic))
	{
		error = utility::translateWStringToString(diagnostic);
		return nullptr;
	}
#if defined(BOREAL_DEPLOY) && !defined(BOREAL_COOKED_PERMUTATIONS)
	if (file.logical_name.starts_with(L"engine:/") && variant.developmentOnly())
	{
		error = "Development-only permutation is unavailable in Deploy for " + source;
		return nullptr;
	}
#endif
#ifdef BOREAL_COOKED_PERMUTATIONS
	if (file.logical_name.starts_with(L"engine:/"))
	{
		const auto dxil = cookedPermutation(variant.id());
		if (dxil.empty())
		{
			error = "Missing compiled permutation for " + source;
			return nullptr;
		}
		return buildShader({ dxil.begin(), dxil.end() }, variant, state_->create_instance);
	}
#endif
	std::vector<LPCWSTR> arguments{ file.logical_name.c_str() };
	// DXC searches relative to the including file first. The dot also registers each virtual root as a directory.
	if (file.logical_name.starts_with(L"project:/"))
	{
		arguments.insert(arguments.end(), { L"-I", L"project:." });
	}
	arguments.insert(arguments.end(), { L"-I", L"engine:.", L"-I", L"vendor:." });
	arguments.push_back(L"-E");
	arguments.push_back(variant.entry.c_str());

	arguments.push_back(L"-T");
	arguments.push_back(variant.profile.c_str());

	arguments.push_back(L"-HV 2021");
#ifdef BOREAL_DEPLOY
	arguments.push_back(L"-Qstrip_reflect");
#endif

	if (generate_debug_info_)
	{
		arguments.push_back(DXC_ARG_DEBUG);  // Enable debug information
		arguments.push_back(L"-Qembed_debug");  // Embed debug information in the shader bytecode
	}

#if defined(BOREAL_RELEASE)
	arguments.push_back(L"-O3");
#elif defined(BOREAL_DEBUG)
	arguments.push_back(L"-Od");
#endif

	std::vector<std::wstring> wide_strings;
	wide_strings.reserve(variant.defines.size());
	for (const ShaderDefine& define : variant.defines)
	{
		wide_strings.push_back(define.name + L"=" + define.value);
		arguments.push_back(L"-D");
		arguments.push_back(wide_strings.back().c_str());
	}

	const auto compile = [&](ShaderDependencies& includes) -> D3D12ShaderCache::Bytecode
	{
		// DXC objects belong to one cache miss. No compiler state crosses worker threads.
		Microsoft::WRL::ComPtr<IDxcCompiler3> compiler;
		Microsoft::WRL::ComPtr<IDxcUtils> utils;
		if (FAILED(state_->create_instance(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler))) ||
			FAILED(state_->create_instance(CLSID_DxcUtils, IID_PPV_ARGS(&utils))))
		{
			error = "Failed to create DXC compiler or utilities.";
			return {};
		}

		DxcBuffer dxc_shader_source = {};
		dxc_shader_source.Size = shader_source.size();
		dxc_shader_source.Ptr = shader_source.data();
		dxc_shader_source.Encoding = DXC_CP_UTF8;

		IncludeHandler include_handler(*utils.Get(), state_->resolver, &includes);

		Microsoft::WRL::ComPtr<IDxcResult> compile_result;
		const HRESULT compile_call = compiler->Compile(
			&dxc_shader_source,
			arguments.data(),
			static_cast<UINT32>(arguments.size()),
			&include_handler,
			IID_PPV_ARGS(&compile_result));
		if (FAILED(compile_call))
		{
			error = std::format("DXC invocation failed (HRESULT 0x{:08X}).", static_cast<uint32_t>(compile_call));
			return {};
		}

		HRESULT compile_status = E_FAIL;
		const HRESULT status_call = compile_result->GetStatus(&compile_status);
		const std::string diagnostics = getDxcDiagnostics(compile_result.Get());
		if (FAILED(status_call) || FAILED(compile_status))
		{
			error = (diagnostics.empty() ? "No compiler diagnostics." : diagnostics) + include_handler.attempts();
			return {};
		}
		if (!diagnostics.empty())
		{
			LOG_WARNING("DXC", "Shader '{}': {}", source, diagnostics);
		}

		Microsoft::WRL::ComPtr<IDxcBlob> bytecode;
		if (FAILED(compile_result->GetResult(&bytecode)) || !bytecode || bytecode->GetBufferSize() == 0)
		{
			error = "Shader compilation produced empty bytecode.";
			return {};
		}

		const uint8_t* data = static_cast<const uint8_t*>(bytecode->GetBufferPointer());
		const size_t size = bytecode->GetBufferSize();
		return { data, data + size };
	};

	auto dxil = state_->cache->getOrCompile(file, arguments, options.dependencies, compile);
	if (dxil.empty())
	{
		if (error.empty())
		{
			error = "Shader dependencies changed during compilation.";
		}
		return nullptr;
	}
	return buildShader(std::move(dxil), variant, state_->create_instance);
}

}  // namespace render
