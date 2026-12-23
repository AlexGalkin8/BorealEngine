#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>


namespace render {

// Serialize root and library access while allowing independent driver PSO builds.
class D3D12PipelineCache
{
public:
	explicit D3D12PipelineCache(ID3D12Device9& device);
	~D3D12PipelineCache();

	HRESULT rootSignature(ID3DBlob& serialized, Microsoft::WRL::ComPtr<ID3D12RootSignature>& root, uint64_t& key);
	HRESULT create(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, uint64_t root_key,
		Microsoft::WRL::ComPtr<ID3D12PipelineState>& result);
	HRESULT create(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc, uint64_t root_key,
		Microsoft::WRL::ComPtr<ID3D12PipelineState>& result);

private:
	template<typename Desc>
	HRESULT acquire(const Desc& desc, uint64_t root_key, Microsoft::WRL::ComPtr<ID3D12PipelineState>& result);
	bool restore();
	bool save();

	std::mutex mutex_;
	ID3D12Device9& device_;
	std::unordered_map<std::string, Microsoft::WRL::ComPtr<ID3D12RootSignature>> roots_;
	std::filesystem::path path_;
	std::unordered_set<uint64_t> entries_;
	// CreatePipelineLibrary borrows the original bytes until the COM object is released.
	std::vector<uint8_t> backing_;
	Microsoft::WRL::ComPtr<ID3D12PipelineLibrary> library_;
	uint64_t root_hits_ = 0;
	uint64_t root_us_ = 0;
	uint64_t hits_ = 0;
	uint64_t creates_ = 0;
	uint64_t stored_ = 0;
	uint64_t create_us_ = 0;
	uint64_t load_us_ = 0;
	uint64_t store_us_ = 0;
	uint64_t init_us_ = 0;
	uint64_t bytes_ = 0;
};

}  // namespace render
