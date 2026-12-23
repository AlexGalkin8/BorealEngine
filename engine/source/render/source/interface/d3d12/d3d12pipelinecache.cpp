#include "d3d12pipelinecache.hpp"
#include "d3d12common.hpp"

#include <engine/core/utility/log.h>

#include <dxgi1_6.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <span>
#include <type_traits>


namespace render {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Microsoft::WRL::ComPtr;

constexpr size_t kMaxBytes = 256 * 1024 * 1024;
constexpr uint64_t kMagic = 0x314f53504c524f42ull;

uint64_t elapsed(Clock::time_point start)
{
	return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
}

// Never hash descriptor pointers, padding, debug names or an old CachedPSO.
class PipelineKey
{
public:
	void bytes(const void* data, size_t size)
	{
		const auto* p = static_cast<const uint8_t*>(data);
		// DXIL containers can be several MB. Process whole words without assuming alignment.
		while (size >= sizeof(uint64_t))
		{
			uint64_t word;
			std::memcpy(&word, p, sizeof(word));
			value = std::rotl(value ^ word, 27) * 0x9e3779b185ebca87ull;
			p += sizeof(word);
			size -= sizeof(word);
		}
		for (size_t i = 0; i < size; ++i)
		{
			value = (value ^ p[i]) * 1099511628211ull;
		}
	}

	template<typename... Fields>
	void add(Fields... fields)
	{
		static_assert(((std::is_integral_v<Fields> || std::is_enum_v<Fields>) && ...));
		(bytes(&fields, sizeof(fields)), ...);
	}

	void shader(const D3D12_SHADER_BYTECODE& code)
	{
		add(code.BytecodeLength);
		bytes(code.pShaderBytecode, code.BytecodeLength);
	}

	uint64_t value = 14695981039346656037ull;
};

uint64_t nativeKey(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc, uint64_t root)
{
	PipelineKey key;
	key.add('C', root, desc.NodeMask, desc.Flags);
	key.shader(desc.CS);
	return key.value;
}


uint64_t nativeKey(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, uint64_t root)
{
	PipelineKey key;
	key.add('G', root, desc.NodeMask, desc.Flags, desc.SampleMask, desc.SampleDesc.Count, desc.SampleDesc.Quality,
		desc.PrimitiveTopologyType, desc.IBStripCutValue, desc.NumRenderTargets, desc.DSVFormat);
	key.shader(desc.VS);
	key.shader(desc.PS);
	key.shader(desc.DS);
	key.shader(desc.HS);
	key.shader(desc.GS);
	key.add(desc.InputLayout.NumElements);
	for (UINT i = 0; i < desc.InputLayout.NumElements; ++i)
	{
		const auto& e = desc.InputLayout.pInputElementDescs[i];
		key.bytes(e.SemanticName, std::strlen(e.SemanticName) + 1);
		key.add(e.SemanticIndex, e.Format, e.InputSlot, e.AlignedByteOffset, e.InputSlotClass, e.InstanceDataStepRate);
	}
	key.add(desc.BlendState.AlphaToCoverageEnable, desc.BlendState.IndependentBlendEnable);
	for (UINT i = 0; i < desc.NumRenderTargets; ++i)
	{
		const auto& b = desc.BlendState.RenderTarget[i];
		key.add(desc.RTVFormats[i], b.BlendEnable, b.LogicOpEnable, b.SrcBlend, b.DestBlend, b.BlendOp, b.SrcBlendAlpha,
			b.DestBlendAlpha, b.BlendOpAlpha, b.LogicOp, b.RenderTargetWriteMask);
	}
	const auto& r = desc.RasterizerState;
	key.add(r.FillMode, r.CullMode, r.FrontCounterClockwise, r.DepthBias, std::bit_cast<uint32_t>(r.DepthBiasClamp),
		std::bit_cast<uint32_t>(r.SlopeScaledDepthBias), r.DepthClipEnable, r.MultisampleEnable, r.AntialiasedLineEnable,
		r.ForcedSampleCount, r.ConservativeRaster);
	const auto& d = desc.DepthStencilState;
	key.add(d.DepthEnable, d.DepthWriteMask, d.DepthFunc, d.StencilEnable, d.StencilReadMask, d.StencilWriteMask);
	for (const auto& face : { d.FrontFace, d.BackFace })
	{
		key.add(face.StencilFailOp, face.StencilDepthFailOp, face.StencilPassOp, face.StencilFunc);
	}
	// Stream output is not exposed by GraphicsPipelineDesc.
	return key.value;
}


std::wstring environment(const wchar_t* name)
{
	wchar_t* value = nullptr;
	_wdupenv_s(&value, nullptr, name);
	const std::wstring result = value ? value : L"";
	std::free(value);
	return result;
}


fs::path libraryPath(ID3D12Device9& device)
{
	fs::path root = environment(L"BOREAL_PSO_CACHE_DIR");
	if (root.empty())
	{
		root = environment(L"LOCALAPPDATA");
		if (root.empty())
		{
			return {};
		}
		root /= L"BorealEngine/cache/pso";
	}

	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGIAdapter1> adapter;
	LARGE_INTEGER driver{};
	const LUID luid = device.GetAdapterLuid();
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
		FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))) ||
		FAILED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)))
	{
		return {};
	}
	// Partition by the active runtime binary. D3D12 validates compatibility again on load.
	HMODULE runtime = GetModuleHandleW(L"d3d12core.dll");
	if (!runtime)
	{
		runtime = GetModuleHandleW(L"d3d12.dll");
	}
	std::wstring name(32768, L'\0');
	const DWORD length = runtime ? GetModuleFileNameW(runtime, name.data(), static_cast<DWORD>(name.size())) : 0;
	if (!length || length >= name.size())
	{
		return {};
	}
	name.resize(length);
	std::error_code error;
	const auto timestamp = fs::last_write_time(name, error);
	if (error)
	{
		return {};
	}
	fs::create_directories(root, error);
	if (error)
	{
		return {};
	}
	return root / std::format(L"v1-{:08x}{:08x}-{:016x}-{}.bpso", static_cast<uint32_t>(luid.HighPart),
		luid.LowPart, driver.QuadPart, timestamp.time_since_epoch().count());
}

}  // namespace


D3D12PipelineCache::D3D12PipelineCache(ID3D12Device9& device)
	: device_(device)
{
	const auto start = Clock::now();
	const auto mode = environment(L"BOREAL_PSO_CACHE");
	D3D12_FEATURE_DATA_SHADER_CACHE caps{};
	if (FAILED(device_.CheckFeatureSupport(D3D12_FEATURE_SHADER_CACHE, &caps, sizeof(caps))) ||
		!(caps.SupportFlags & D3D12_SHADER_CACHE_SUPPORT_LIBRARY))
	{
		return;
	}
	LOG_INFO("PSO", "Shader cache capabilities={:#x}", static_cast<unsigned>(caps.SupportFlags));
	if (mode != L"on" && mode != L"refresh")
	{
		return;
	}
	path_ = libraryPath(device_);
	if (path_.empty())
	{
		LOG_WARNING("PSO", "Cannot determine the pipeline library location or driver identity.");
		return;
	}
	if (mode == L"refresh" || !restore())
	{
		std::error_code error;
		if (mode != L"refresh" && fs::exists(path_, error))
		{
			LOG_WARNING("PSO", "Rejected pipeline library. Rebuilding from the current descriptors.");
		}
		entries_.clear();
		backing_.clear();
		if (FAILED(device_.CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&library_))))
		{
			LOG_WARNING("PSO", "Pipeline library unavailable. Falling back to normal creation.");
		}
	}
	init_us_ = elapsed(start);
}


bool D3D12PipelineCache::restore()
{
	std::ifstream file(path_, std::ios::binary | std::ios::ate);
	const std::streamoff length = file.tellg();
	if (length <= 0 || length > static_cast<std::streamoff>(kMaxBytes))
	{
		return false;
	}
	file.seekg(0);
	backing_.resize(static_cast<size_t>(length));
	if (!file.read(reinterpret_cast<char*>(backing_.data()), length))
	{
		return false;
	}
	std::span<const uint8_t> data(backing_);
	auto take = [&](uint64_t& value)
	{
		if (data.size() < sizeof(value))
		{
			return false;
		}
		std::memcpy(&value, data.data(), sizeof(value));
		data = data.subspan(sizeof(value));
		return true;
	};
	uint64_t magic = 0;
	uint64_t checksum = 0;
	uint64_t count = 0;
	if (!take(magic) || magic != kMagic || !take(checksum))
	{
		return false;
	}
	PipelineKey hash;
	hash.bytes(data.data(), data.size());
	if (hash.value != checksum || !take(count) || count > 65536 || count >= data.size() / sizeof(uint64_t))
	{
		return false;
	}
	for (uint64_t i = 0; i < count; ++i)
	{
		uint64_t id = 0;
		if (!take(id) || !entries_.insert(id).second)
		{
			return false;
		}
	}
	if (FAILED(device_.CreatePipelineLibrary(data.data(), data.size(), IID_PPV_ARGS(&library_))))
	{
		return false;
	}
	bytes_ = backing_.size();
	return true;
}


bool D3D12PipelineCache::save()
{
	const size_t length = library_->GetSerializedSize();
	const size_t header = (3 + entries_.size()) * sizeof(uint64_t);
	if (!length || entries_.size() > 65536 || length > kMaxBytes - header)
	{
		return false;
	}
	std::vector<uint64_t> data((header + length + 7) / 8);
	data[0] = kMagic;
	data[2] = entries_.size();
	std::copy(entries_.begin(), entries_.end(), data.begin() + 3);
	auto* bytes = reinterpret_cast<uint8_t*>(data.data());
	if (FAILED(library_->Serialize(bytes + header, length)))
	{
		return false;
	}
	PipelineKey hash;
	hash.bytes(bytes + 16, header + length - 16);
	data[1] = hash.value;
	auto temp = path_;
	temp += std::format(L".{}.{}.tmp", GetCurrentProcessId(), GetCurrentThreadId());
	std::ofstream file(temp, std::ios::binary | std::ios::trunc);
	file.write(reinterpret_cast<const char*>(bytes), header + length);
	file.close();
	if (file && MoveFileExW(temp.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING))
	{
		bytes_ = header + length;
		return true;
	}
	std::error_code ignored;
	fs::remove(temp, ignored);
	return false;
}


D3D12PipelineCache::~D3D12PipelineCache()
{
	const auto start = Clock::now();
	if (library_ && stored_ && !save())
	{
		LOG_WARNING("PSO", "Failed to save pipeline library.");
	}
	LOG_INFO("PSO", "roots={} reused={} root_ms={:.3f} creates={} create_ms={:.3f} hits={} load_ms={:.3f} "
		"stored={} store_ms={:.3f} init_ms={:.3f} save_ms={:.3f} bytes={}", roots_.size(), root_hits_, root_us_ / 1000.0,
		creates_, create_us_ / 1000.0, hits_, load_us_ / 1000.0, stored_, store_us_ / 1000.0,
		init_us_ / 1000.0, elapsed(start) / 1000.0, bytes_);
}


HRESULT D3D12PipelineCache::rootSignature(ID3DBlob& serialized, ComPtr<ID3D12RootSignature>& root, uint64_t& key)
{
	const auto start = Clock::now();
	std::lock_guard lock(mutex_);
	const std::string bytes(static_cast<const char*>(serialized.GetBufferPointer()), serialized.GetBufferSize());
	PipelineKey hash;
	hash.bytes(bytes.data(), bytes.size());
	key = hash.value;
	if (const auto it = roots_.find(bytes); it != roots_.end())
	{
		root = it->second;
		++root_hits_;
		root_us_ += elapsed(start);
		return S_OK;
	}
	const HRESULT result = device_.CreateRootSignature(0, bytes.data(), bytes.size(), IID_PPV_ARGS(&root));
	if (SUCCEEDED(result))
	{
		roots_.emplace(bytes, root);
		SET_D3D12_RESOURCE_DEBUG_NAME(root.Get(), std::format("RootSignature_{:016x}", key).c_str());
	}
	root_us_ += elapsed(start);
	return result;
}


template<typename Desc>
HRESULT D3D12PipelineCache::acquire(const Desc& desc, uint64_t root_key, ComPtr<ID3D12PipelineState>& result)
{
	const auto start = Clock::now();
	std::unique_lock lock(mutex_);
	constexpr bool graphics = std::is_same_v<Desc, D3D12_GRAPHICS_PIPELINE_STATE_DESC>;
	uint64_t id = 0;
	std::wstring name;
	if (library_)
	{
		id = nativeKey(desc, root_key);
		name = std::format(L"{:016x}", id);
		if (entries_.contains(id))
		{
			HRESULT loaded;
			if constexpr (graphics)
			{
				loaded = library_->LoadGraphicsPipeline(name.c_str(), &desc, IID_PPV_ARGS(&result));
			}
			else
			{
				loaded = library_->LoadComputePipeline(name.c_str(), &desc, IID_PPV_ARGS(&result));
			}
			if (SUCCEEDED(loaded))
			{
				++hits_;
				load_us_ += elapsed(start);
				return S_OK;
			}
			LOG_WARNING("PSO", "Library load failed ({:#x}). Retrying normal creation.", static_cast<uint32_t>(loaded));
		}
		load_us_ += elapsed(start);
	}
	lock.unlock();
	const auto begin = Clock::now();
	HRESULT created;
	if constexpr (graphics)
	{
		created = device_.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&result));
	}
	else
	{
		created = device_.CreateComputePipelineState(&desc, IID_PPV_ARGS(&result));
	}
	const auto duration = elapsed(begin);
	lock.lock();
	++creates_;
	create_us_ += duration;
	if (SUCCEEDED(created) && library_ && !entries_.contains(id))
	{
		const auto store = Clock::now();
		if (SUCCEEDED(library_->StorePipeline(name.c_str(), result.Get())))
		{
			entries_.insert(id);
			++stored_;
		}
		else if (!stored_)
		{
			LOG_WARNING("PSO", "Pipeline library rejected the first PSO. Disabling storage.");
			library_.Reset();
		}
		store_us_ += elapsed(store);
	}
	return created;
}


HRESULT D3D12PipelineCache::create(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, uint64_t root_key, ComPtr<ID3D12PipelineState>& result)
{
	return acquire(desc, root_key, result);
}


HRESULT D3D12PipelineCache::create(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc, uint64_t root_key, ComPtr<ID3D12PipelineState>& result)
{
	return acquire(desc, root_key, result);
}

}  // namespace render
