#pragma once

#include "d3d12descriptorheap.hpp"
#include "d3d12devicediagnostics.hpp"
#include "d3d12resource.hpp"
#include "d3d12commandqueue.hpp"
#include "interface/renderdevice.h"

#include <atomic>
#include <vector>


struct ID3D12Device9;
struct IDXGIFactory6;
struct IDXGIAdapter4;
struct ID3D12DescriptorHeap;
struct ID3D12CommandQueue;
struct ID3D12CommandSignature;
struct ID3D12Resource;
struct D3D12_RESOURCE_DESC;
struct D3D12_HEAP_PROPERTIES;


namespace render {

class D3D12SubmissionThread;

class D3D12RenderDevice final : public IRenderDevice
{
	friend class IRenderDevice;
	friend class D3D12SwapChain;
	friend class D3D12Buffer;
	friend class D3D12ResourceManager;

public:
	std::unique_ptr<ISwapChain> createSwapChain(const platform::IWindow& window) override;
	std::unique_ptr<ITextureReadback> createTextureReadback(const ITexture& texture) override;


	// Command list management
	[[nodiscard]] ICommandList* acquireCommandList(ECommandListType type, const std::string& name) override;
	[[nodiscard]] bool submitCommandList(ICommandList& command_list) override;
	QueueFence executeCommandLists(ECommandListType type) override;
	void copyTextureToReadback(ICommandList& commands, const ITexture& texture, ITextureReadback& readback) override;

	// GPU synchronization
	QueueFence signalQueue(ECommandListType queue) override;
	QueueFence waitQueue(ECommandListType consumer, QueueFence producer) override;
	bool isFenceComplete(QueueFence fence) const override;
	bool waitForFence(QueueFence fence) override;
	bool waitGpuIdle() override;
	void waitForShutdown() override;
	bool hasSubmissionFailure() const override;
#ifdef BOREAL_PROFILING
	void collectGpuTimings() override;
	void collectMemoryStatistics() override;
#endif
	VideoMemoryStatistics getVideoMemoryStatistics() override;
#ifndef BOREAL_DEPLOY
	void reloadChangedShaders() override;
	bool pollShaderReload() override;
	void cancelShaderReload() override;
	GpuAllocatorStatistics getGpuAllocatorStatistics() const override;
	DescriptorStatistics getDescriptorStatistics() const override;
	uint64_t getAdapterIdentifier() const override;
	GpuWorkStatistics getGpuWorkStatistics() const override;
	void resetDescriptorPeaks() override;
	void setGpuWorkCollectionEnabled(bool enabled) override;
	float readFloatTexturePixel(ITexture& texture, uint32_t x, uint32_t y) override;
#endif

	D3D12SubmissionThread* submissionThread() const { return submission_thread_.get(); }
	bool flushSubmissions();

	// D3D12-specific getters
	ID3D12Device9* const getD3D12Device() const { return device_; }
	IDXGIFactory6* const getD3D12DxgiFactory() const { return dxgi_factory_; }
	ID3D12CommandSignature* getDrawIndexedCommandSignature() const { return draw_indexed_signature_; }
	ID3D12CommandSignature* getDispatchCommandSignature() const { return dispatch_signature_; }

	D3D12_RESOURCE_STATES pendingState(ECommandListType type, ID3D12Resource* resource, D3D12_RESOURCE_STATES fallback)
	{
		return withQueue(type, fallback, [&](auto& queue) { return queue.pendingState(resource, fallback); });
	}
	bool waitDependencies(ECommandListType type, const D3D12ResourceStateTracker::Dependencies& waits);
	FenceValue prepareResources(const D3D12ResourceStateTracker::Submission& submission,
		const D3D12ResourceStateTracker::Dependencies& waits);
	ID3D12CommandQueue* const getDirectCommandQueue() const { return direct_queue_->getD3D12CommandQueue(); }
	ID3D12CommandQueue* const getComputeCommandQueue() const { return compute_queue_->getD3D12CommandQueue(); }
	ID3D12CommandQueue* const getCopyCommandQueue() const { return copy_queue_->getD3D12CommandQueue(); }

	D3D12DescriptorHeap* getRtvDescriptorHeap() const { return rtv_descriptor_heap_.get(); }
	D3D12DescriptorHeap* getDsvDescriptorHeap() const { return dsv_descriptor_heap_.get(); }
	D3D12DescriptorHeap* getCbvSrvUavCpuDescriptorHeap() const { return cbv_srv_uav_cpu_descriptor_heap_.get(); }
	D3D12ShaderVisibleDescriptorHeap* getCbvSrvUavDescriptorHeap() const { return cbv_srv_uav_descriptor_heap_.get(); }

	D3D12ShaderVisibleDescriptorHeap::Allocation allocateShaderDescriptors(uint32_t count, D3D12ShaderVisibleDescriptorHeap::Exhaustion* exhaustion);

	[[nodiscard]] bool allocateResource(D3D12Resource& output, D3D12_HEAP_TYPE heap, const D3D12_RESOURCE_DESC& desc,
		D3D12_RESOURCE_STATES initial_state, const D3D12_CLEAR_VALUE* clear_value = nullptr) const;

#ifndef BOREAL_DEPLOY
	bool isGpuWorkCollectionEnabled() const { return collect_gpu_work_.load(std::memory_order_relaxed); }
	void recordGpuWork(ECommandListType type, uint64_t microseconds);
#endif

	~D3D12RenderDevice() override;

private:
	D3D12RenderDevice();

#ifdef BOREAL_PROFILING
	void profileResource(ID3D12Resource& resource, const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE heap, uint64_t size) const;
#endif

	std::unique_ptr<ITexture> createTexture(const ITexture::Desc& desc) override;
	std::unique_ptr<IBuffer> createBuffer(const IBuffer::Desc& desc) override;

	static std::unique_ptr<D3D12RenderDevice> create(const CreationDesc& creation_desc);

private:
	template<class Result, class Action>
	Result withQueue(ECommandListType type, Result failure, Action action) const
	{
		switch (type)
		{
		case ECommandListType::kDirect: return action(*direct_queue_);
		case ECommandListType::kCompute: return action(*compute_queue_);
		case ECommandListType::kCopy: return action(*copy_queue_);
		}
		return failure;
	}
	void reportResourceFailure(HRESULT result, const char* operation, D3D12_HEAP_TYPE heap, const D3D12_RESOURCE_DESC& desc) const;
	bool submissionBlocked() const;
	bool stopSubmission() const;
	bool observeDeviceRemoval(std::string_view operation) const;
	void failRecording(std::string_view action, std::string_view name, ECommandListType type);
	QueueFence recordSignal(ECommandListType type, FenceValue value);
	void reclaimShaderDescriptors();

	std::mutex execution_mutex_;
	mutable std::atomic<bool> submission_failed_ = false;
	mutable D3D12DeviceDiagnostics diagnostics_;
	IDXGIFactory6* dxgi_factory_ = nullptr;
	IDXGIAdapter4* adapter_ = nullptr;
	ID3D12Device9* device_ = nullptr;
	Microsoft::WRL::ComPtr<D3D12MA::Allocator> allocator_;
	ID3D12CommandSignature* draw_indexed_signature_ = nullptr;
	ID3D12CommandSignature* dispatch_signature_ = nullptr;
#ifdef BOREAL_PROFILING
	core::IProfiler* profiler_ = nullptr;
	uint64_t last_memory_sample_ms_ = 0;
#endif
	VideoMemoryStatistics video_memory_statistics_;
	uint64_t next_video_memory_sample_ms_ = 0;
	uint32_t budget_sample_index_ = 0;
#ifndef BOREAL_DEPLOY
	std::atomic_bool collect_gpu_work_ = false;
	// Each queue serializes its timestamp collection. The menu can read these counters concurrently.
	std::array<std::atomic<uint64_t>, 3> gpu_work_microseconds_{};
	std::array<std::atomic<uint64_t>, 3> gpu_work_command_lists_{};
#endif

	std::unique_ptr<D3D12DescriptorHeap> rtv_descriptor_heap_;
	std::unique_ptr<D3D12DescriptorHeap> dsv_descriptor_heap_;
	std::unique_ptr<D3D12DescriptorHeap> cbv_srv_uav_cpu_descriptor_heap_;
	std::unique_ptr<D3D12ShaderVisibleDescriptorHeap> cbv_srv_uav_descriptor_heap_;

	std::unique_ptr<D3D12SubmissionThread> submission_thread_;
	std::unique_ptr<D3D12CommandQueue<ECommandListType::kDirect>>  direct_queue_;
	std::unique_ptr<D3D12CommandQueue<ECommandListType::kCompute>> compute_queue_;
	std::unique_ptr<D3D12CommandQueue<ECommandListType::kCopy>>    copy_queue_;
};

}  // namespace render
