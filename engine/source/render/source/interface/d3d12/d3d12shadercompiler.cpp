#include "d3d12shadercompiler.hpp"

#include "interface/shader.hpp"
#include "d3d12common.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>

#include <vector>
#include <filesystem>
#include <fstream>
#include <type_traits>
#include <utility>
#include <unordered_map>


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


static std::filesystem::path resolveShaderPath(std::filesystem::path shader_name)
{
	if (!shader_name.has_extension())
	{
		shader_name += ".hlsl";
	}
	return (D3D12ShaderCompiler::getShaderDirectory() / shader_name).lexically_normal();
}


static bool loadShaderSourceFromFile(const std::filesystem::path& path, std::string& source, std::vector<std::filesystem::path>* dependencies)
{
	if (dependencies)
	{
		dependencies->push_back(path);
	}
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	const std::streamoff size = file.tellg();
	if (size < 0)
	{
		return false;
	}
	source.resize(static_cast<size_t>(size));
	file.seekg(0);
	return static_cast<bool>(file.read(source.data(), size));
}


#ifndef BOREAL_DEPLOY
// A running executable cannot pick up changes to CPU field offsets, flags or dispatch sizes.
// Lazy pipelines must see the same contracts as pipelines compiled at startup.
using SharedShaderHeaders = std::unordered_map<std::filesystem::path, std::string>;

static const SharedShaderHeaders& getSharedShaderHeaders()
{
	static const SharedShaderHeaders headers = []()
	{
		SharedShaderHeaders result;
		std::error_code error;
		const auto directory = D3D12ShaderCompiler::getShaderDirectory() / L"shared";
		std::filesystem::recursive_directory_iterator it(directory, error);
		for (; !error && it != std::filesystem::recursive_directory_iterator{}; it.increment(error))
		{
			const auto& path = it->path();
			std::string source;
			if (path.extension() == L".hlsli" && loadShaderSourceFromFile(path, source, nullptr))
			{
				result.emplace(path.lexically_normal(), std::move(source));
			}
		}
		return result;
	}();
	return headers;
}


bool D3D12ShaderCompiler::canReloadShaders()
{
	std::string source;
	for (const auto& [path, original] : getSharedShaderHeaders())
	{
		if (!loadShaderSourceFromFile(path, source, nullptr) || source != original)
		{
			LOG_WARNING("ShaderReload", "Shared header '{}' changed. Rebuild and restart, or restore the header.", path.string());
			return false;
		}
	}
	return true;
}
#endif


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

	IncludeHandler(IDxcUtils& utils, std::vector<std::filesystem::path>* dependencies)
		: utils_(utils)
		, dependencies_(dependencies)
	{
	}

	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** ppvObject) override
	{
		return E_NOTIMPL;
	}

	HRESULT STDMETHODCALLTYPE LoadSource(_In_ LPCWSTR pFilename, _COM_Outptr_ IDxcBlob** ppIncludeSource) override
	{
		*ppIncludeSource = nullptr;
		std::string shader_source;
		const std::filesystem::path filename(pFilename);
		const std::filesystem::path path = resolveShaderPath(filename);
		std::error_code error;
#ifndef BOREAL_DEPLOY
		const auto& headers = getSharedShaderHeaders();
		if (const auto header = headers.find(path); header != headers.end())
		{
			if (dependencies_)
			{
				dependencies_->push_back(path);
			}
			return createInclude(header->second, ppIncludeSource);
		}
#endif
		if (!std::filesystem::is_regular_file(path, error) && filename.is_relative())
		{
			// A new local include can fix a failed reload or take precedence over the staged fallback.
			if (dependencies_)
			{
				dependencies_->push_back(path);
			}
			const auto include = (std::filesystem::path(utility::getExecutableDirectory()) / L"shader-includes" / filename)
				.lexically_normal();
			if (!loadShaderSourceFromFile(include, shader_source, dependencies_))
			{
				return E_FAIL;
			}
		}
		else if (!loadShaderSourceFromFile(path, shader_source, dependencies_))
		{
			return E_FAIL;
		}

		return createInclude(shader_source, ppIncludeSource);
	}

private:
	HRESULT createInclude(const std::string& shader_source, IDxcBlob** ppIncludeSource)
	{
		Microsoft::WRL::ComPtr<IDxcBlobEncoding> include;
		const HRESULT result = utils_.CreateBlob(shader_source.data(), static_cast<UINT32>(shader_source.size()), CP_UTF8, &include);
		*ppIncludeSource = include.Detach();
		return result;
	}

private:
	IDxcUtils& utils_;
	std::vector<std::filesystem::path>* dependencies_;
	ULONG counter = 0;
};

struct D3D12ShaderCompiler::DxcState
{
	struct ModuleDeleter
	{
		void operator()(HMODULE module) const { FreeLibrary(module); }
	};

	// Keep the DLL loaded until the DXC interfaces have been released.
	std::unique_ptr<std::remove_pointer_t<HMODULE>, ModuleDeleter> module;
	Microsoft::WRL::ComPtr<IDxcCompiler3> compiler;
	Microsoft::WRL::ComPtr<IDxcUtils> utils;
};


std::unique_ptr<D3D12ShaderCompiler> D3D12ShaderCompiler::create(bool generate_debug_info)
{
#ifndef BOREAL_DEPLOY
	getSharedShaderHeaders();
#endif
	std::unique_ptr<DxcState> state = std::make_unique<DxcState>();
#ifdef BOREAL_DEPLOY
	const std::filesystem::path library = std::filesystem::path(utility::getExecutableDirectory()) / L"dxcompiler.dll";
	state->module.reset(LoadLibraryExW(library.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
#else
	state->module.reset(LoadLibraryW(L"dxcompiler.dll"));
#endif
	ASSERT_MSG_RETURN_NULL(state->module, L"Failed to load dxcompiler.dll. Message: %s", utility::getWinApiLastErrorString().c_str());

	const DxcCreateInstanceProc dxc_create_instance_func =
		reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(state->module.get(), "DxcCreateInstance"));
	ASSERT_MSG_RETURN_NULL(dxc_create_instance_func, "Failed to get DxcCreateInstance function address");

	D3D12_ASSERT_RETURN_NULL(dxc_create_instance_func(CLSID_DxcCompiler, IID_PPV_ARGS(&state->compiler)));
	D3D12_ASSERT_RETURN_NULL(dxc_create_instance_func(CLSID_DxcUtils, IID_PPV_ARGS(&state->utils)));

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
#ifndef BOREAL_DEPLOY
	if (!shader && options.hot_reload)
	{
		LOG_ERROR("DXC", "Failed to reload shader '{}' ({}): {}", source, utility::translateWStringToString(entry_point), error);
		return nullptr;
	}
#endif
	ASSERT_MSG_RETURN_NULL(shader, "Failed to compile shader '%s': %s", source.c_str(), error.c_str());
	return shader;
}


const std::filesystem::path& D3D12ShaderCompiler::getShaderDirectory()
{
	static const std::filesystem::path directory = []()
	{
		const std::filesystem::path executable_directory(utility::getExecutableDirectory());
		const std::filesystem::path staged_path = executable_directory / L"shaders";
#ifndef BOREAL_DEPLOY
		std::error_code error;
		if (!std::filesystem::is_directory(staged_path, error))
		{
			for (std::filesystem::path parent = executable_directory; !parent.empty(); parent = parent.parent_path())
			{
				const std::filesystem::path source_path = parent / L"engine/shaders";
				if (std::filesystem::is_directory(source_path, error))
				{
					return source_path;
				}
				if (parent == parent.root_path())
				{
					break;
				}
			}
		}
#endif
		return staged_path;
	}();
	return directory;
}


D3D12ShaderCompiler::~D3D12ShaderCompiler() = default;


D3D12ShaderCompiler::D3D12ShaderCompiler(std::unique_ptr<DxcState> state, bool generate_debug_info)
	: IShaderCompiler(generate_debug_info)
	, state_(std::move(state))
{
}


std::unique_ptr<IShader> D3D12ShaderCompiler::compileShader(EShaderType type, const std::string& source, std::wstring_view entry_point,
	std::span<const ShaderDefine> defines, ShaderCompileOptions options, std::string& error) const
{
	if (source.empty() || entry_point.empty())
	{
		error = "Shader source name and entry point must be specified.";
		return nullptr;
	}
	const std::filesystem::path shader_path = resolveShaderPath(source);
	std::string shader_source;
	if (!loadShaderSourceFromFile(shader_path, shader_source, options.dependencies))
	{
		error = "Could not read the shader source file.";
		return nullptr;
	}

	const std::wstring source_name = shader_path.filename().wstring();
	const std::wstring entry_name(entry_point);
	std::vector<LPCWSTR> arguments{ source_name.c_str() };
	arguments.push_back(L"-E");
	arguments.push_back(entry_name.c_str());

	arguments.push_back(L"-T");
	arguments.push_back(translateShaderTypeToDxcTargetProfile(type));

	arguments.push_back(L"-HV 2021");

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
	wide_strings.reserve(defines.size());
	for (const ShaderDefine& define : defines)
	{
		wide_strings.push_back(define.name + L"=" + define.value);
		arguments.push_back(L"-D");
		arguments.push_back(wide_strings.back().c_str());
	}

	DxcBuffer dxc_shader_source = {};
	dxc_shader_source.Size = shader_source.size();
	dxc_shader_source.Ptr = shader_source.data();
	dxc_shader_source.Encoding = DXC_CP_UTF8;

	IncludeHandler include_handler(*state_->utils.Get(), options.dependencies);

	Microsoft::WRL::ComPtr<IDxcResult> compile_result;
	const HRESULT compile_call = state_->compiler->Compile(
		&dxc_shader_source,
		arguments.data(),
		static_cast<UINT32>(arguments.size()),
		&include_handler,
		IID_PPV_ARGS(&compile_result));
	if (FAILED(compile_call))
	{
		error = std::format("DXC invocation failed (HRESULT 0x{:08X}).", static_cast<uint32_t>(compile_call));
		return nullptr;
	}

	HRESULT compile_status = E_FAIL;
	const HRESULT status_call = compile_result->GetStatus(&compile_status);
	const std::string diagnostics = getDxcDiagnostics(compile_result.Get());
	if (FAILED(status_call) || FAILED(compile_status))
	{
		error = diagnostics.empty() ? "No compiler diagnostics." : diagnostics;
		return nullptr;
	}
	if (!diagnostics.empty())
	{
		LOG_WARNING("DXC", "Shader '{}': {}", source, diagnostics);
	}

	Microsoft::WRL::ComPtr<IDxcBlob> bytecode;
	if (FAILED(compile_result->GetResult(&bytecode)) || !bytecode || bytecode->GetBufferSize() == 0)
	{
		error = "Shader compilation produced empty bytecode.";
		return nullptr;
	}

	const uint8_t* data = static_cast<const uint8_t*>(bytecode->GetBufferPointer());
	const size_t size = bytecode->GetBufferSize();
	std::unique_ptr<D3D12ShaderReflection> reflection = D3D12ShaderReflection::create(state_->utils.Get(), compile_result.Get());

	return std::unique_ptr<IShader>(new IShader(std::vector<uint8_t>(data, data + size), std::move(reflection)));
}


std::unique_ptr<D3D12ShaderReflection> D3D12ShaderReflection::create(IDxcUtils* utils, IDxcResult* compile_result)
{
	Microsoft::WRL::ComPtr<IDxcBlob> reflection_blob;
	Microsoft::WRL::ComPtr<IDxcBlobUtf16> reflection_name;
	compile_result->GetOutput(DXC_OUT_REFLECTION, IID_PPV_ARGS(&reflection_blob), &reflection_name);

	if (reflection_blob)
	{
		DxcBuffer reflection_buffer;
		reflection_buffer.Ptr = reflection_blob->GetBufferPointer();
		reflection_buffer.Size = reflection_blob->GetBufferSize();
		reflection_buffer.Encoding = 0;

		Microsoft::WRL::ComPtr<ID3D12ShaderReflection> shader_reflection;
		if (FAILED(utils->CreateReflection(&reflection_buffer, IID_PPV_ARGS(&shader_reflection))))
		{
			return nullptr;
		}

		D3D12_SHADER_DESC shader_desc;
		if (FAILED(shader_reflection->GetDesc(&shader_desc)))
		{
			return nullptr;
		}

		// Input parameters
		std::vector<D3D12_SIGNATURE_PARAMETER_DESC> input_parameters(shader_desc.InputParameters);
		for (UINT i = 0; i < shader_desc.InputParameters; i++)
		{
			D3D12_SIGNATURE_PARAMETER_DESC param;
			shader_reflection->GetInputParameterDesc(i, &param);
			input_parameters.push_back(param);
		}

		// Constant buffers
		std::vector<D3D12_SHADER_BUFFER_DESC> constant_buffers(shader_desc.ConstantBuffers);
		for (UINT i = 0; i < shader_desc.ConstantBuffers; i++)
		{
			ID3D12ShaderReflectionConstantBuffer* cb = shader_reflection->GetConstantBufferByIndex(i);
			D3D12_SHADER_BUFFER_DESC cb_desc;
			cb->GetDesc(&cb_desc);
			constant_buffers.push_back(cb_desc);
		}

		// Bound resources (textures, samplers, UAVs, etc.)
		std::vector<D3D12_SHADER_INPUT_BIND_DESC> resource_bindings(shader_desc.BoundResources);
		for (UINT i = 0; i < shader_desc.BoundResources; i++)
		{
			D3D12_SHADER_INPUT_BIND_DESC bind_desc;
			shader_reflection->GetResourceBindingDesc(i, &bind_desc);
			resource_bindings.push_back(bind_desc);
		}

		uint32_t thread_group_x = 0, thread_group_y = 0, thread_group_z = 0;
		shader_reflection->GetThreadGroupSize(&thread_group_x, &thread_group_y, &thread_group_z);
	}

	return std::unique_ptr<D3D12ShaderReflection>();
}

}  // namespace render
