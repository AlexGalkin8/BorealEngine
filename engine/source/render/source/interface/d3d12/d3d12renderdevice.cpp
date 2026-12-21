#include "d3d12renderdevice.hpp"
#include "d3d12common.hpp"
#include "d3d12swapchain.hpp"
#include "d3d12fence.hpp"
#include "d3d12descriptorheap.hpp"
#include "d3d12commandqueue.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12texture.hpp"
#include "d3d12texturereadback.hpp"
#include "d3d12buffer.hpp"
#include "pipelinestatemanager.hpp"
#include "interface/gpuresourcemanager.h"

#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>
#include <engine/platform/window.h>

#ifndef BOREAL_DEPLOY
#include "d3d12pipelinestatemanager.hpp"

#include <engine/core/utility/debugstats.h>

#include <limits>
#endif

#ifdef BOREAL_PROFILING
#include <engine/core/utility/profilerinterface.h>
#endif


namespace render {

#ifndef BOREAL_DEPLOY
namespace {

constexpr GUID kMemoryProfileData = { 0xb7f4a187, 0xdf88, 0x4626, { 0xba, 0xad, 0x96, 0xd2, 0xc4, 0x83, 0xe7, 0x9c } };

struct MemorySegmentPlots
{
	VideoMemorySegment VideoMemoryStatistics::*segment;
	const char* usage;
	const char* budget;
};

constexpr MemorySegmentPlots kMemorySegmentPlots[] = {
	{ &VideoMemoryStatistics::local, "DXGI/Local usage", "DXGI/Local budget" },
	{ &VideoMemoryStatistics::non_local, "DXGI/Non-local usage", "DXGI/Non-local budget" },
};

class D3D12MemoryAllocation final : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IUnknown>
{
public:
	void recordAllocation([[maybe_unused]] core::IProfiler* profiler, const char* pool, uint64_t size, bool cpu_visible)
	{
		if (cpu_visible)
		{
			stat_ = &core::DebugStats::registerStat("CPU memory for GPU resources", pool, core::EDebugStatType::kMemory);
			size_ = static_cast<int64_t>(size);
			stat_->add(size_);
		}
#ifdef BOREAL_PROFILING
		profiler_ = profiler;
		if (profiler_)
		{
			profiler_->recordMemoryAllocation(pool, this, size);
		}
#endif
	}

	~D3D12MemoryAllocation() override
	{
		if (stat_)
		{
			stat_->add(-size_);
		}
#ifdef BOREAL_PROFILING
		if (profiler_)
		{
			profiler_->recordMemoryFree(this);
		}
#endif
	}

private:
	core::DebugStat* stat_ = nullptr;
	int64_t size_ = 0;
#ifdef BOREAL_PROFILING
	core::IProfiler* profiler_ = nullptr;
#endif
};


const char* getCommittedResourceMemoryPool(const D3D12_RESOURCE_DESC& desc, const D3D12_HEAP_PROPERTIES& heap)
{
	switch (heap.Type)
	{
	case D3D12_HEAP_TYPE_UPLOAD: return "D3D12 upload";
	case D3D12_HEAP_TYPE_READBACK: return "D3D12 readback";
	default: return desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? "D3D12 buffers" : "D3D12 textures";
	}
}

}  // namespace
#endif


#ifndef BOREAL_DEPLOY
static core::DebugStat& getShaderVisibleAllocationFailureCount()
{
	static core::DebugStat& failures = core::DebugStats::registerStat(
		"RHI", "Shader-visible allocation failures", core::EDebugStatType::kPersistent, "RHI/Shader-visible allocation failures");
	return failures;
}
#endif


#ifdef BOREAL_DEBUG
static void initDebugLayer(bool enable_validation)
{
	Microsoft::WRL::ComPtr<ID3D12Debug> debug_layer;
	if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug_layer))))
	{
		debug_layer->EnableDebugLayer();
		LOG_INFO("D3D12", "Debug validation layer enabled.");

		if (enable_validation)
		{
			Microsoft::WRL::ComPtr<ID3D12Debug1> debug_layer_1;
			if (SUCCEEDED((debug_layer->QueryInterface(IID_PPV_ARGS(&debug_layer_1)))))
			{
				debug_layer_1->SetEnableGPUBasedValidation(true);
				LOG_INFO("D3D12", "GPU-based validation enabled.");
			}
		}
	}
	else
	{
		LOG_WARNING("D3D12", "Unable to enable the debug validation layer.");
	}
}


static void initDxgiDebug(DWORD& out_dxgi_debug_flags)
{
	Microsoft::WRL::ComPtr<IDXGIInfoQueue> dxgi_info_queue;
	if (SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(dxgi_info_queue.GetAddressOf()))))
	{
		out_dxgi_debug_flags = DXGI_CREATE_FACTORY_DEBUG;

		dxgi_info_queue->SetBreakOnSeverity(DXGI_DEBUG_ALL, DXGI_INFO_QUEUE_MESSAGE_SEVERITY_ERROR, true);
		dxgi_info_queue->SetBreakOnSeverity(DXGI_DEBUG_ALL, DXGI_INFO_QUEUE_MESSAGE_SEVERITY_CORRUPTION, true);

		DXGI_INFO_QUEUE_MESSAGE_ID hide[] =
		{
			80 /* IDXGISwapChain::GetContainingOutput */,
		};
		DXGI_INFO_QUEUE_FILTER filter = {};
		filter.DenyList.NumIDs = _countof(hide);
		filter.DenyList.pIDList = hide;
		dxgi_info_queue->AddStorageFilterEntries(DXGI_DEBUG_DXGI, &filter);
	}
}
#endif // BOREAL_DEBUG


#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
static bool isWindowsDeveloperModeEnabled()
{
	HKEY h_key;
	LSTATUS result = RegOpenKeyEx(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AppModelUnlock", 0, KEY_READ, &h_key);
	if (result == ERROR_SUCCESS)
	{
		DWORD keyValue, keySize = sizeof(DWORD);
		result = RegQueryValueEx(h_key, L"AllowDevelopmentWithoutDevLicense", 0, NULL, (byte*)&keyValue, &keySize);
		if (result == ERROR_SUCCESS && keyValue == 1)
		{
			RegCloseKey(h_key);
			return true;
		}
		RegCloseKey(h_key);
	}
	return false;
}
#endif


static HRESULT initBestGpuAdapter(IDXGIFactory6* dxgi_factory, Microsoft::WRL::ComPtr<IDXGIAdapter4>& out_adapter)
{
	HRESULT hr = DXGI_ERROR_NOT_FOUND;
	Microsoft::WRL::ComPtr<IDXGIAdapter4> adapter;
	for (UINT adapter_index = 0;
		dxgi_factory->EnumAdapterByGpuPreference(adapter_index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND;
		++adapter_index)
	{
		DXGI_ADAPTER_DESC3 desc;
		adapter->GetDesc3(&desc);
		if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
			continue;
		out_adapter = adapter;
		hr = S_OK;
		break;
	}
	return hr;
}


#ifndef BOREAL_DEPLOY
static void printAdapterInfo(IDXGIAdapter4* adapter)
{
	DXGI_ADAPTER_DESC3 desc = {};
	D3D12_ASSERT_RETURN_VOID(adapter->GetDesc3(&desc));
	LOG_INFO("D3D12", "Selected GPU: {}", utility::translateWStringToString(desc.Description));
}
#endif


static bool isDirectXRaytracingSupport(ID3D12Device* device)
{
	D3D12_FEATURE_DATA_D3D12_OPTIONS5 feature_support = {};
	if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &feature_support, sizeof(feature_support))))
		return false;
	return feature_support.RaytracingTier != D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
}


std::unique_ptr<D3D12RenderDevice> D3D12RenderDevice::create(const CreationDesc& creation_desc)
{
	DWORD dxgi_factory_flags = 0;

#ifdef BOREAL_DEBUG
	initDebugLayer(creation_desc.enable_debug_validation_layer);
	initDxgiDebug(dxgi_factory_flags);
#endif

	Microsoft::WRL::ComPtr<IDXGIFactory6> dxgi_factory;
	D3D12_ASSERT_RETURN_NULL(CreateDXGIFactory2(dxgi_factory_flags, IID_PPV_ARGS(&dxgi_factory)));

	Microsoft::WRL::ComPtr<IDXGIAdapter4> adapter;
	D3D12_ASSERT_RETURN_NULL(initBestGpuAdapter(dxgi_factory.Get(), adapter));

#ifndef BOREAL_DEPLOY
	printAdapterInfo(adapter.Get());
#endif

	Microsoft::WRL::ComPtr<ID3D12Device9> device;
	D3D12_ASSERT_RETURN_NULL(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	SET_D3D12_RESOURCE_DEBUG_NAME(device.Get(), "D3D12RenderDevice::device_");

#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
	if (isWindowsDeveloperModeEnabled())
	{
		device->SetStablePowerState(TRUE);
		LOG_INFO("D3D12", "Developer Mode is enabled. Requested a stable power state for GPU timing.");
	}
#endif

	std::unique_ptr<D3D12RenderDevice> render_device(new D3D12RenderDevice());
	render_device->render_info_.is_ray_tracing_support = isDirectXRaytracingSupport(device.Get());
	D3D12_FEATURE_DATA_D3D12_OPTIONS1 options = {};
	render_device->render_info_.supports_wave_operations =
		SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options, sizeof(options))) && options.WaveOps;
	D3D12_FEATURE_DATA_D3D12_OPTIONS binding_options = {};
	render_device->render_info_.supports_unbounded_srv_tables =
		SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &binding_options, sizeof(binding_options))) &&
		binding_options.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_2;

	D3D12_INDIRECT_ARGUMENT_DESC argument = {};
	argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
	const D3D12_COMMAND_SIGNATURE_DESC signature = { sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), 1, &argument, 0 };
	D3D12_ASSERT_RETURN_NULL(device->CreateCommandSignature(&signature, nullptr, IID_PPV_ARGS(&render_device->draw_indexed_signature_)));

	render_device->dxgi_factory_ = dxgi_factory.Detach();
	render_device->adapter_ = adapter.Detach();
	render_device->device_ = device.Detach();

	render_device->rtv_descriptor_heap_ = D3D12DescriptorHeap::create(
		render_device->device_,
		D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
		kD3D12RTVDescriptorCount);

	render_device->dsv_descriptor_heap_ = D3D12DescriptorHeap::create(
		render_device->device_,
		D3D12_DESCRIPTOR_HEAP_TYPE_DSV,
		kD3D12DSVDescriptorCount);

	render_device->cbv_srv_uav_cpu_descriptor_heap_ = D3D12DescriptorHeap::create(
		render_device->device_,
		D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
		kD3D12SRVDescriptorCount);

	render_device->cbv_srv_uav_descriptor_heap_ = D3D12ShaderVisibleDescriptorHeap::create(
		render_device->device_,
		D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
		kD3D12ShaderVisibleDescriptorCount);

	render_device->direct_queue_  = D3D12CommandQueue<ECommandListType::kDirect>::create(*render_device);
	ASSERT_MSG_RETURN_NULL(render_device->direct_queue_ != nullptr, "D3D12RenderDevice: failed to create direct queue wrapper");

	render_device->compute_queue_ = D3D12CommandQueue<ECommandListType::kCompute>::create(*render_device);
	ASSERT_MSG_RETURN_NULL(render_device->compute_queue_ != nullptr, "D3D12RenderDevice: failed to create compute queue wrapper");

	render_device->copy_queue_    = D3D12CommandQueue<ECommandListType::kCopy>::create(*render_device);
	ASSERT_MSG_RETURN_NULL(render_device->copy_queue_ != nullptr,    "D3D12RenderDevice: failed to create copy queue wrapper");

#ifdef BOREAL_PROFILING
	render_device->profiler_ = creation_desc.profiler;
	render_device->direct_queue_->setProfiler(creation_desc.profiler);
	render_device->compute_queue_->setProfiler(creation_desc.profiler);
	render_device->copy_queue_->setProfiler(creation_desc.profiler);
	if (creation_desc.profiler)
	{
		for (const MemorySegmentPlots& segment : kMemorySegmentPlots)
		{
			creation_desc.profiler->configurePlot(segment.usage, core::EProfilePlotFormat::kMemory);
			creation_desc.profiler->configurePlot(segment.budget, core::EProfilePlotFormat::kMemory);
		}
	}
#endif
#ifndef BOREAL_DEPLOY
	getShaderVisibleAllocationFailureCount();
#endif

	return render_device;
}


std::unique_ptr<ISwapChain> D3D12RenderDevice::createSwapChain(const platform::IWindow& window)
{
	return D3D12SwapChain::create(*this, window);
}


std::unique_ptr<ITextureReadback> D3D12RenderDevice::createTextureReadback(const ITexture& texture)
{
	return D3D12TextureReadback::create(*this, texture);
}


std::unique_ptr<ITexture> D3D12RenderDevice::createTexture(const ITexture::Desc& desc)
{
	return D3D12Texture::create(*this, desc);
}


std::unique_ptr<IBuffer> D3D12RenderDevice::createBuffer(const IBuffer::Desc& desc)
{
	return D3D12Buffer::create(*this, desc);
}


ICommandList& D3D12RenderDevice::acquireCommandList(ECommandListType type, const std::string& name)
{
	D3D12CommandList* command_list = nullptr;

	switch (type)
	{
	case ECommandListType::kDirect:
		command_list = &static_cast<D3D12CommandList&>(direct_queue_->acquireCommandList(name));
		break;
	case ECommandListType::kCompute:
		command_list = &static_cast<D3D12CommandList&>(compute_queue_->acquireCommandList(name));
		break;
	case ECommandListType::kCopy:
		command_list = &static_cast<D3D12CommandList&>(copy_queue_->acquireCommandList(name));
		break;
	default:
		ASSERT_FAIL("Invalid command list type");
		command_list = &static_cast<D3D12CommandList&>(direct_queue_->acquireCommandList(name));
		break;
	}

	command_list->beginRecording();
	return *command_list;
}


void D3D12RenderDevice::submitCommandList(ICommandList& command_list)
{
	D3D12CommandList& d3d12_command_list = static_cast<D3D12CommandList&>(command_list);
	d3d12_command_list.endRecording();

	switch (d3d12_command_list.getType())
	{
	case ECommandListType::kDirect:
		direct_queue_->addPendingCommandList(command_list);
		break;
	case ECommandListType::kCompute:
		compute_queue_->addPendingCommandList(command_list);
		break;
	case ECommandListType::kCopy:
		copy_queue_->addPendingCommandList(command_list);
		break;
	default:
		ASSERT_FAIL("Invalid command list type");
		break;
	}
}

FenceValue D3D12RenderDevice::executeCommandLists(ECommandListType type)
{
	switch (type)
	{
	case ECommandListType::kDirect:
	{
		const FenceValue fence = direct_queue_->executePendingCommandLists();
		if (resource_manager_ && fence)
		{
			resource_manager_->deferredReleases().recordSubmission(fence);
		}
		return fence;
	}
	case ECommandListType::kCompute:
		return compute_queue_->executePendingCommandLists();
	case ECommandListType::kCopy:
		return copy_queue_->executePendingCommandLists();
	}
	return 0;
}


void D3D12RenderDevice::copyTextureToReadback(ICommandList& commands, const ITexture& texture, ITextureReadback& readback)
{
	static_cast<D3D12TextureReadback&>(readback).copyFrom(commands, texture);
}


bool D3D12RenderDevice::isDirectQueueComplete(FenceValue value) const
{
	const FenceValue completed = direct_queue_->getD3D12Fence().getCompletedValue();
	return completed != kInvalidFenceValue && completed >= value;
}


void D3D12RenderDevice::waitForDirectQueue(FenceValue value)
{
	direct_queue_->waitValue(value);
}


void D3D12RenderDevice::waitGpuIdle()
{
	if (direct_queue_) direct_queue_->waitGpuIdle();
	if (compute_queue_) compute_queue_->waitGpuIdle();
	if (copy_queue_) copy_queue_->waitGpuIdle();
}


#ifdef BOREAL_PROFILING
void D3D12RenderDevice::collectGpuTimings()
{
	direct_queue_->collectGpuTimings();
	compute_queue_->collectGpuTimings();
	copy_queue_->collectGpuTimings();
}


void D3D12RenderDevice::collectMemoryStatistics()
{
	if (!profiler_ || profiler_->getCaptureId() == 0)
	{
		return;
	}

	constexpr uint64_t kMemorySampleIntervalMs = 250;
	const uint64_t now_ms = GetTickCount64();
	if (now_ms - last_memory_sample_ms_ < kMemorySampleIntervalMs)
	{
		return;
	}
	last_memory_sample_ms_ = now_ms;

	const VideoMemoryStatistics statistics = getVideoMemoryStatistics();
	for (const MemorySegmentPlots& plots : kMemorySegmentPlots)
	{
		const VideoMemorySegment& segment = statistics.*plots.segment;
		if (segment.available)
		{
			profiler_->recordPlot(plots.usage, static_cast<int64_t>(segment.usage));
			profiler_->recordPlot(plots.budget, static_cast<int64_t>(segment.budget));
		}
	}
}
#endif


VideoMemoryStatistics D3D12RenderDevice::getVideoMemoryStatistics()
{
	const uint64_t now_ms = GetTickCount64();
	if (now_ms >= next_video_memory_sample_ms_)
	{
		const auto query_segment = [this](DXGI_MEMORY_SEGMENT_GROUP group)
		{
			DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
			const HRESULT result = adapter_->QueryVideoMemoryInfo(0, group, &info);
			return VideoMemorySegment{ info.CurrentUsage, info.Budget, SUCCEEDED(result) };
		};
		video_memory_statistics_ = { query_segment(DXGI_MEMORY_SEGMENT_GROUP_LOCAL), query_segment(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL) };
		next_video_memory_sample_ms_ = now_ms + 250;
	}
	return video_memory_statistics_;
}


#ifndef BOREAL_DEPLOY
void D3D12RenderDevice::reloadChangedShaders()
{
	static_cast<D3D12PipelineStateManager&>(*pipeline_state_manager_).reloadChangedShaders();
}


DescriptorStatistics D3D12RenderDevice::getDescriptorStatistics() const
{
	DescriptorStatistics statistics;
	statistics.rtv = rtv_descriptor_heap_->getStatistics();
	statistics.dsv = dsv_descriptor_heap_->getStatistics();
	statistics.cpu_cbv_srv_uav = cbv_srv_uav_cpu_descriptor_heap_->getStatistics();
	statistics.shader_visible_cbv_srv_uav =
		cbv_srv_uav_descriptor_heap_->getStatistics(statistics.largest_shader_visible_free_range);
	return statistics;
}


uint64_t D3D12RenderDevice::getAdapterIdentifier() const
{
	const LUID id = device_->GetAdapterLuid();
	return (static_cast<uint64_t>(static_cast<uint32_t>(id.HighPart)) << 32) | id.LowPart;
}


GpuWorkStatistics D3D12RenderDevice::getGpuWorkStatistics() const
{
	GpuWorkStatistics statistics;
	for (size_t index = 0; index < statistics.size(); ++index)
	{
		statistics[index] = { gpu_work_microseconds_[index].load(std::memory_order_relaxed),
			gpu_work_command_lists_[index].load(std::memory_order_relaxed) };
	}
	return statistics;
}


void D3D12RenderDevice::resetDescriptorPeaks()
{
	rtv_descriptor_heap_->resetPeakUsage();
	dsv_descriptor_heap_->resetPeakUsage();
	cbv_srv_uav_cpu_descriptor_heap_->resetPeakUsage();
	cbv_srv_uav_descriptor_heap_->resetPeakUsage();
}


void D3D12RenderDevice::setGpuWorkCollectionEnabled(bool enabled)
{
	collect_gpu_work_.store(enabled, std::memory_order_relaxed);
}
#endif


D3D12ShaderVisibleDescriptorHeap::Allocation D3D12RenderDevice::allocateShaderDescriptors(
	uint32_t count, D3D12ShaderVisibleDescriptorHeap::Exhaustion* exhaustion)
{
	D3D12ShaderVisibleDescriptorHeap& heap = *cbv_srv_uav_descriptor_heap_;
	const bool fits_heap = count <= heap.getCapacity();
	D3D12ShaderVisibleDescriptorHeap::Allocation allocation = heap.allocate(count, fits_heap ? nullptr : exhaustion);
	if (!allocation.isValid() && fits_heap)
	{
		heap.reclaim(ECommandListType::kDirect, direct_queue_->getD3D12Fence().getCompletedValue());
		heap.reclaim(ECommandListType::kCompute, compute_queue_->getD3D12Fence().getCompletedValue());
		allocation = heap.allocate(count, exhaustion);
	}

#ifndef BOREAL_DEPLOY
	if (!allocation.isValid())
	{
		getShaderVisibleAllocationFailureCount().add(1);
	}
#endif

	return allocation;
}


#ifndef BOREAL_DEPLOY
void D3D12RenderDevice::profileCommittedResource(
	ID3D12Resource& resource, const D3D12_RESOURCE_DESC& desc, const D3D12_HEAP_PROPERTIES& heap) const
{
	const bool cpu_visible = heap.Type == D3D12_HEAP_TYPE_UPLOAD || heap.Type == D3D12_HEAP_TYPE_READBACK;
	core::IProfiler* profiler = nullptr;
#ifdef BOREAL_PROFILING
	profiler = profiler_;
#endif
	if (!cpu_visible && !profiler)
	{
		return;
	}

	const uint64_t size = device_->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
	if (size == 0 || size == (std::numeric_limits<uint64_t>::max)())
	{
		return;
	}

	const Microsoft::WRL::ComPtr<D3D12MemoryAllocation> allocation = Microsoft::WRL::Make<D3D12MemoryAllocation>();
	if (!allocation)
	{
		return;
	}

	// The native resource releases this marker after its final reference, including references held by upload commands.
	D3D12_ASSERT_RETURN_VOID(resource.SetPrivateDataInterface(kMemoryProfileData, allocation.Get()), "Failed to attach memory profiling data");
	allocation->recordAllocation(profiler, getCommittedResourceMemoryPool(desc, heap), size, cpu_visible);
}


void D3D12RenderDevice::recordGpuWork(ECommandListType type, uint64_t microseconds)
{
	const size_t index = static_cast<size_t>(type);
	gpu_work_microseconds_[index].fetch_add(microseconds, std::memory_order_relaxed);
	gpu_work_command_lists_[index].fetch_add(1, std::memory_order_relaxed);
}
#endif


D3D12RenderDevice::D3D12RenderDevice()
	: IRenderDevice()
	, dxgi_factory_(nullptr)
	, adapter_(nullptr)
	, device_(nullptr)
{
}


D3D12RenderDevice::~D3D12RenderDevice()
{
	// Destroy queue pools and cached PSOs before reporting live device objects.
	waitGpuIdle();
	if (resource_manager_)
	{
		// Pass destructors still need access to the device and its resource manager.
		resource_manager_->deferredReleases().drainAfterIdle();
	}
	pipeline_state_manager_.reset();
	direct_queue_.reset();
	compute_queue_.reset();
	copy_queue_.reset();
	resource_manager_.reset();
	cbv_srv_uav_descriptor_heap_.reset();
	cbv_srv_uav_cpu_descriptor_heap_.reset();
	dsv_descriptor_heap_.reset();
	rtv_descriptor_heap_.reset();

	D3D12_SAFE_RELEASE(draw_indexed_signature_);
	D3D12_SAFE_RELEASE(device_);
	D3D12_SAFE_RELEASE(adapter_);
	D3D12_SAFE_RELEASE(dxgi_factory_);

#if defined(BOREAL_DEBUG)
	// A device-scoped report would keep the device alive through its debug interface.
	// Report through DXGI after releasing all application-owned graphics objects.
	Microsoft::WRL::ComPtr<IDXGIDebug1> debug_layer;
	if (SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&debug_layer))))
	{
		debug_layer->ReportLiveObjects(DXGI_DEBUG_ALL,
			static_cast<DXGI_DEBUG_RLO_FLAGS>(DXGI_DEBUG_RLO_DETAIL | DXGI_DEBUG_RLO_IGNORE_INTERNAL));
	}
#endif
}

#ifndef BOREAL_DEPLOY
float D3D12RenderDevice::readFloatTexturePixel(ITexture& texture, uint32_t x, uint32_t y)
{
	ASSERT_MSG_RETURN(texture.getDesc().format == ETextureFormat::kR32_Float && x < texture.getWidth() && y < texture.getHeight(),
		0.0f, "Readback requires a valid R32_FLOAT texel");

	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC desc = {};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
	desc.Height = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	Microsoft::WRL::ComPtr<ID3D12Resource> readback;
	D3D12_ASSERT_RETURN(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
		D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)), 0.0f);
	profileCommittedResource(*readback.Get(), desc, heap);

	ICommandList& commands = acquireCommandList(ECommandListType::kDirect, "Read viewport object ID");
	D3D12CommandList& d3d12_commands = static_cast<D3D12CommandList&>(commands);
	D3D12_TEXTURE_COPY_LOCATION source = {};
	source.pResource = static_cast<D3D12Texture&>(texture).getResource();
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	D3D12_TEXTURE_COPY_LOCATION destination = {};
	destination.pResource = readback.Get();
	destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	destination.PlacedFootprint.Footprint = { DXGI_FORMAT_R32_FLOAT, 1, 1, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT };
	const D3D12_BOX box = { x, y, 0, x + 1, y + 1, 1 };
	commands.transitionTexture(texture, EResourceState::kShaderResource, EResourceState::kCopySrc);
	d3d12_commands.getD3D12CommandList()->CopyTextureRegion(&destination, 0, 0, 0, &source, &box);
	commands.transitionTexture(texture, EResourceState::kCopySrc, EResourceState::kShaderResource);
	submitCommandList(commands);
	waitForDirectQueue(executeCommandLists(ECommandListType::kDirect));

	const D3D12_RANGE read_range = { 0, sizeof(float) };
	void* mapped = nullptr;
	D3D12_ASSERT_RETURN(readback->Map(0, &read_range, &mapped), 0.0f);
	const float value = *static_cast<const float*>(mapped);
	const D3D12_RANGE written_range = {};
	readback->Unmap(0, &written_range);
	return value;
}
#endif


}  // namespace render
