#include "d3d12renderdevice.hpp"
#include "d3d12submissionthread.hpp"

#include <cstdlib>
#include <string_view>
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

#include <D3D12MemAlloc.h>

#ifndef BOREAL_DEPLOY
#include "d3d12pipelinestatemanager.hpp"

#include <engine/core/utility/debugstats.h>

#include <limits>
#endif

#ifdef BOREAL_PROFILING
#include <engine/core/utility/profilerinterface.h>
#endif


namespace render {

D3D12Resource::D3D12Resource() = default;
D3D12Resource::D3D12Resource(ID3D12Resource2* back_buffer) : resource_(back_buffer) {}
D3D12Resource::D3D12Resource(const D3D12Resource&) = default;
D3D12Resource::D3D12Resource(D3D12Resource&&) noexcept = default;
D3D12Resource::~D3D12Resource() = default;


uint64_t D3D12Resource::getAllocationSize() const
{
	return allocation_ ? allocation_->GetSize() : 0;
}


#ifdef BOREAL_PROFILING
namespace {

constexpr GUID kMemoryProfileData = { 0xb7f4a187, 0xdf88, 0x4626, { 0xba, 0xad, 0x96, 0xd2, 0xc4, 0x83, 0xe7, 0x9c } };

struct MemorySegmentPlots
{
	VideoMemorySegment VideoMemoryStatistics::*segment;
	const char* usage;
	const char* budget;
};

constexpr MemorySegmentPlots kMemorySegmentPlots[] = {
	{ &VideoMemoryStatistics::local, "D3D12MA/Local usage", "D3D12MA/Local budget" },
	{ &VideoMemoryStatistics::non_local, "D3D12MA/Non-local usage", "D3D12MA/Non-local budget" },
};

class ResourceProfileMarker final : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IUnknown>
{
public:
	ResourceProfileMarker(core::IProfiler& profiler, const char* pool, uint64_t size)
		: profiler_(profiler)
	{
		profiler_.recordMemoryAllocation(pool, this, size);
	}

	~ResourceProfileMarker() override { profiler_.recordMemoryFree(this); }

private:
	core::IProfiler& profiler_;
};


const char* getResourceMemoryPool(const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE heap)
{
	switch (heap)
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
		"Render Device", "Shader-visible allocation failures", core::EDebugStatType::kPersistent, "Render Device/Shader-visible allocation failures");
	return failures;
}
#endif


#ifndef BOREAL_DEPLOY
static bool initDebugLayer(bool enable_validation)
{
	Microsoft::WRL::ComPtr<ID3D12Debug> debug_layer;
	if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug_layer))))
	{
		debug_layer->EnableDebugLayer();
		LOG_INFO("D3D12", "Debug validation layer enabled.");

		if (enable_validation)
		{
			Microsoft::WRL::ComPtr<ID3D12Debug1> debug_layer_1;
			if (SUCCEEDED(debug_layer->QueryInterface(IID_PPV_ARGS(&debug_layer_1))))
			{
				debug_layer_1->SetEnableGPUBasedValidation(true);
				LOG_INFO("D3D12", "GPU-based validation enabled. Using explicit geometry bindings for precise state tracking.");
				return true;
			}
		}
	}
	else
	{
		LOG_WARNING("D3D12", "Unable to enable the debug validation layer.");
	}
	return false;
}
#endif


#ifdef BOREAL_DEBUG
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


static RayTracingDeviceSupport queryRayTracingSupport(ID3D12Device9& device)
{
	RayTracingDeviceSupport support = {};
	D3D12_FEATURE_DATA_D3D12_OPTIONS5 options = {};
	support.tier_query_succeeded = SUCCEEDED(device.CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options, sizeof(options)));
	if (support.tier_query_succeeded)
		support.dxr_tier = static_cast<uint32_t>(options.RaytracingTier);

	D3D12_FEATURE_DATA_SHADER_MODEL shader_model = { D3D_SHADER_MODEL_6_6 };
	support.shader_model_query_succeeded = SUCCEEDED(device.CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shader_model, sizeof(shader_model)));
	support.shader_model_6_6 = support.shader_model_query_succeeded && shader_model.HighestShaderModel >= D3D_SHADER_MODEL_6_6;

	if (support.tier_query_succeeded && options.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1)
	{
		// ID3D12Device9 already includes the device-side AS methods. Probe a closed list without submitting GPU work.
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> command_list;
		support.build_interfaces = SUCCEEDED(device.CreateCommandList1(
			0, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(&command_list)));
	}

	LOG_INFO("D3D12", "DXR probe: tier={}.{} (query={}), SM 6.6={} (query={}), build interfaces={}.",
		support.dxr_tier / 10, support.dxr_tier % 10, support.tier_query_succeeded ? "ok" : "failed",
		support.shader_model_6_6, support.shader_model_query_succeeded ? "ok" : "failed", support.build_interfaces);
	return support;
}


std::unique_ptr<D3D12RenderDevice> D3D12RenderDevice::create(const CreationDesc& creation_desc)
{
	DWORD dxgi_factory_flags = 0;

#ifdef BOREAL_DEBUG
	const bool gpu_validation = initDebugLayer(creation_desc.enable_debug_validation_layer);
	initDxgiDebug(dxgi_factory_flags);
#elif !defined(BOREAL_DEPLOY)
	const bool gpu_validation = creation_desc.enable_debug_validation_layer && initDebugLayer(true);
#else
	constexpr bool gpu_validation = false;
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
	// GBV loses precise COMMON state tracking after ExecuteIndirect changes VB/IB/root bindings (#1044).
	// A DRAW_INDEXED-only signature still validates the GPU-generated draw arguments.
	render_device->render_info_.supports_indirect_geometry_bindings = !gpu_validation;
	render_device->render_info_.ray_tracing = queryRayTracingSupport(*device.Get());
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

	D3D12_INDIRECT_ARGUMENT_DESC dispatch_argument = {};
	dispatch_argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
	const D3D12_COMMAND_SIGNATURE_DESC dispatch_signature = { sizeof(D3D12_DISPATCH_ARGUMENTS), 1, &dispatch_argument, 0 };
	D3D12_ASSERT_RETURN_NULL(device->CreateCommandSignature(&dispatch_signature, nullptr, IID_PPV_ARGS(&render_device->dispatch_signature_)));

	render_device->dxgi_factory_ = dxgi_factory.Detach();
	render_device->adapter_ = adapter.Detach();
	render_device->device_ = device.Detach();

	D3D12MA::ALLOCATOR_DESC allocator_desc{};
	allocator_desc.pDevice = render_device->device_;
	allocator_desc.pAdapter = render_device->adapter_;
	allocator_desc.Flags = D3D12MA::ALLOCATOR_FLAG_MSAA_TEXTURES_ALWAYS_COMMITTED;
	D3D12_ASSERT_RETURN_NULL(D3D12MA::CreateAllocator(&allocator_desc, render_device->allocator_.GetAddressOf()));

	render_device->rtv_descriptor_heap_ = D3D12DescriptorHeap::create(
		render_device->device_,
		D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
		kD3D12RTVDescriptorCount);
	if (!render_device->rtv_descriptor_heap_) return nullptr;

	render_device->dsv_descriptor_heap_ = D3D12DescriptorHeap::create(
		render_device->device_,
		D3D12_DESCRIPTOR_HEAP_TYPE_DSV,
		kD3D12DSVDescriptorCount);
	if (!render_device->dsv_descriptor_heap_) return nullptr;

	render_device->cbv_srv_uav_cpu_descriptor_heap_ = D3D12DescriptorHeap::create(
		render_device->device_,
		D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
		kD3D12SRVDescriptorCount);
	if (!render_device->cbv_srv_uav_cpu_descriptor_heap_) return nullptr;

	render_device->cbv_srv_uav_descriptor_heap_ = D3D12ShaderVisibleDescriptorHeap::create(
		render_device->device_,
		D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
		kD3D12ShaderVisibleDescriptorCount);
	if (!render_device->cbv_srv_uav_descriptor_heap_) return nullptr;

	char mode[8]{};
	size_t length = 0;
	if (getenv_s(&length, mode, sizeof(mode), "BOREAL_GPU_SUBMISSION_THREAD") == 0 && std::string_view(mode) == "1")
	{
		render_device->submission_thread_ = std::make_unique<D3D12SubmissionThread>();
		LOG_INFO("D3D12", "GPU Submission Thread enabled");
	}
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


void D3D12RenderDevice::reportResourceFailure(HRESULT result, const char* operation,
	D3D12_HEAP_TYPE heap, const D3D12_RESOURCE_DESC& desc) const
{
	if (observeDeviceRemoval(operation)) return;
	if (result == E_OUTOFMEMORY && !diagnostics_.shouldReportOutOfMemory(GetTickCount64())) return;

	// Allocation also runs on workers. Read D3D12MA directly without touching the render thread's cached sample.
	D3D12MA::Budget local{}, non_local{};
	allocator_->GetBudget(&local, &non_local);
	const char* heap_name = heap == D3D12_HEAP_TYPE_DEFAULT ? "DEFAULT" : heap == D3D12_HEAP_TYPE_UPLOAD ? "UPLOAD" : "READBACK";
	const auto request = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER
		? std::format("{} byte buffer", desc.Width)
		: std::format("{}x{} texture (format {}, layers/depth {}, mips {})", desc.Width, desc.Height,
			static_cast<uint32_t>(desc.Format), desc.DepthOrArraySize, desc.MipLevels);
	constexpr double mib = 1024.0 * 1024.0;
	LOG_ERROR("D3D12", "{} failed for {} {} (HRESULT 0x{:08X}). Usage/budget in MiB: local {:.1f}/{:.1f}, non-local {:.1f}/{:.1f}.",
		operation, heap_name, request, static_cast<uint32_t>(result), local.UsageBytes / mib, local.BudgetBytes / mib,
		non_local.UsageBytes / mib, non_local.BudgetBytes / mib);
}


bool D3D12RenderDevice::allocateResource(D3D12Resource& output, D3D12_HEAP_TYPE heap, const D3D12_RESOURCE_DESC& desc,
	D3D12_RESOURCE_STATES initial_state, const D3D12_CLEAR_VALUE* clear_value) const
{
	ASSERT_MSG_RETURN(!output.get(), false, "Cannot overwrite an allocated resource");
	if (submissionBlocked()) return false;
	D3D12MA::ALLOCATION_DESC allocation{};
	allocation.HeapType = heap;
	const HRESULT result = allocator_->CreateResource(&allocation, &desc, initial_state, clear_value,
		output.allocation_.GetAddressOf(), IID_PPV_ARGS(output.resource_.GetAddressOf()));
	if (FAILED(result))
	{
		reportResourceFailure(result, "CreateResource", heap, desc);
		return false;
	}
#ifdef BOREAL_PROFILING
	if (profiler_) profileResource(*output.get(), desc, heap, output.getAllocationSize());
#endif
	return true;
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


bool D3D12RenderDevice::submissionBlocked() const
{
	if (submission_failed_.load()) return true;
	if (!submission_thread_ || !submission_thread_->hasFailed()) return false;
	stopSubmission();
	observeDeviceRemoval("asynchronous submission");
	return true;
}


// A failure may be observed first by a const fence query on another thread.
// Prevent retirement against a stale Direct fence, including failed Compute and Copy work.
bool D3D12RenderDevice::stopSubmission() const
{
	if (submission_failed_.exchange(true)) return false;
	if (resource_manager_) resource_manager_->deferredReleases().recordSubmission(kInvalidFenceValue);
	return true;
}


bool D3D12RenderDevice::observeDeviceRemoval(std::string_view operation) const
{
	if (diagnostics_.removalReported()) return true;
	if (!device_) return false;
	const HRESULT reason = device_->GetDeviceRemovedReason();
	if (SUCCEEDED(reason)) return false;
	stopSubmission();
	return diagnostics_.deviceRemoved(reason, operation);
}


void D3D12RenderDevice::failRecording(std::string_view action, std::string_view name, ECommandListType type)
{
	if (!stopSubmission() || observeDeviceRemoval(action)) return;
	LOG_ERROR("D3D12", "Cannot {} command list '{}' on queue {}. Stopping submission.",
		action, name, static_cast<uint32_t>(type));
}


ICommandList* D3D12RenderDevice::acquireCommandList(ECommandListType type, const std::string& name)
{
	if (submissionBlocked()) return nullptr;
	auto* list = withQueue<D3D12CommandList*>(type, nullptr, [&](auto& queue) { return queue.acquireCommandList(name); });
	if (list && list->beginRecording()) return list;
	failRecording("acquire", name, type);
	return nullptr;
}


bool D3D12RenderDevice::submitCommandList(ICommandList& command_list)
{
	if (submissionBlocked()) return false;
	auto& list = static_cast<D3D12CommandList&>(command_list);
	const auto type = list.getType();
	if (list.endRecording() && withQueue(type, false, [&](auto& queue) { return queue.addPendingCommandList(list); })) return true;
	failRecording("submit", list.getName(), type);
	return false;
}


QueueFence D3D12RenderDevice::recordSignal(ECommandListType type, FenceValue value)
{
	// Deferred releases are ordered by Direct only. A successful cross-queue
	// wait on Direct gives work from another timeline a Direct retirement point.
	if (value == kInvalidFenceValue)
	{
		if (stopSubmission() && !observeDeviceRemoval("queue submission"))
		{
			LOG_ERROR("D3D12", "Submission failed on the {} queue.", translateCommandListTypeToString(type));
		}
	}
	else if (resource_manager_ && value && type == ECommandListType::kDirect)
	{
		resource_manager_->deferredReleases().recordSubmission(value);
	}
	return { type, value };
}


bool D3D12RenderDevice::waitDependencies(ECommandListType type, const D3D12ResourceStateTracker::Dependencies& waits)
{
	auto* consumer = withQueue<ID3D12CommandQueue*>(type, nullptr, [](const auto& queue) { return queue.getD3D12CommandQueue(); });
	for (size_t index = 0; index < waits.size(); ++index)
	{
		const auto producer = static_cast<ECommandListType>(index);
		if (waits[index] == kInvalidFenceValue) return false;
		if (!waits[index] || producer == type) continue;
		const auto& fence = *withQueue<const D3D12Fence*>(producer, nullptr, [](const auto& queue) { return &queue.fence(); });
		const auto completed = fence.getCompletedValue();
		if (completed == kInvalidFenceValue || (completed < waits[index] && !fence.waitValueOnGpu(waits[index], consumer))) return false;
	}
	return true;
}


FenceValue D3D12RenderDevice::prepareResources(
	const D3D12ResourceStateTracker::Submission& submission, const D3D12ResourceStateTracker::Dependencies& waits)
{
	return direct_queue_->executePrologue(*this, submission, waits);
}


QueueFence D3D12RenderDevice::executeCommandLists(ECommandListType type)
{
	// Resolve dependencies, issue GPU waits and publish the fence as one transaction.
	// Recording and appending lists to unrelated queues remain independent.
	const std::lock_guard lock(execution_mutex_);
	// A failed prepare or wait can leave pending transitions in a partially published state.
	if (submissionBlocked()) return { type, kInvalidFenceValue };
	// Reclaim staging even without profiling or another scene load.
	if (type == ECommandListType::kDirect) copy_queue_->collectCompleted();
	return withQueue(type, QueueFence{ type, kInvalidFenceValue }, [&](auto& queue)
	{
		return recordSignal(type, queue.executePendingCommandLists(*this));
	});
}


QueueFence D3D12RenderDevice::signalQueue(ECommandListType type)
{
	if (submissionBlocked()) return { type, kInvalidFenceValue };
	return withQueue(type, QueueFence{ type, kInvalidFenceValue }, [&](auto& queue)
	{
		return recordSignal(type, queue.signal());
	});
}


QueueFence D3D12RenderDevice::waitQueue(ECommandListType consumer, QueueFence producer)
{
	const QueueFence failure{ consumer, kInvalidFenceValue };
	// A same-queue join does not touch the driver, so it may be the first observer of removal.
	if (hasSubmissionFailure()) return failure;
	const auto* source = withQueue<const D3D12Fence*>(producer.queue, nullptr, [](const auto& queue) { return &queue.fence(); });
	if (!source || producer.value >= source->getNextSignalValue()) return failure;
	// Only the consumer locks submission. Keep the wait and its signal adjacent
	// without taking both queue locks, even for opposite-direction joins.
	return withQueue(consumer, failure, [&](auto& queue) -> QueueFence
	{
		if (producer.empty() || consumer == producer.queue) return { consumer, producer.value };
		return recordSignal(consumer, queue.join(*source, producer.value));
	});
}


void D3D12RenderDevice::copyTextureToReadback(ICommandList& commands, const ITexture& texture, ITextureReadback& readback)
{
	static_cast<D3D12TextureReadback&>(readback).copyFrom(commands, texture);
}


bool D3D12RenderDevice::isFenceComplete(QueueFence fence) const
{
	return withQueue(fence.queue, false, [&](const auto& queue)
	{
		if (fence.empty()) return true;
		const auto completed = queue.completedFence();
		if (completed != kInvalidFenceValue) return completed >= fence.value;
		observeDeviceRemoval("fence polling");
		return false;
	});
}


bool D3D12RenderDevice::waitForFence(QueueFence fence)
{
	const bool completed = withQueue(fence.queue, false, [&](auto& queue) { return queue.waitValue(fence.value); });
	if (!completed) observeDeviceRemoval("fence wait");
	return completed;
}


bool D3D12RenderDevice::flushSubmissions()
{
	if (!submission_thread_ || submission_thread_->flush()) return true;
	stopSubmission();
	observeDeviceRemoval("submission flush");
	return false;
}


bool D3D12RenderDevice::hasSubmissionFailure() const
{
	if (submissionBlocked()) return true;
	if (!direct_queue_ || direct_queue_->completedFence() != kInvalidFenceValue) return false;
	stopSubmission();
	observeDeviceRemoval("Direct fence polling");
	return true;
}


bool D3D12RenderDevice::waitGpuIdle()
{
	// Removal can wake a fence before the submission worker has consumed its native pointers.
	if (observeDeviceRemoval("GPU idle wait"))
	{
		flushSubmissions();
		return false;
	}
	// Still drain the other queues if one wait fails, including during teardown.
	const bool direct_idle = !direct_queue_ || direct_queue_->waitGpuIdle();
	const bool compute_idle = !compute_queue_ || compute_queue_->waitGpuIdle();
	const bool copy_idle = !copy_queue_ || copy_queue_->waitGpuIdle();
	if ((!direct_idle || !compute_idle || !copy_idle) && observeDeviceRemoval("GPU idle wait"))
	{
		flushSubmissions();
		return false;
	}
	diagnostics_.idleWait(direct_idle, compute_idle, copy_idle);
	return direct_idle && compute_idle && copy_idle;
}


void D3D12RenderDevice::waitForShutdown()
{
	if (waitGpuIdle()) return;

	if (!device_) return;
	flushSubmissions();
	if (observeDeviceRemoval("queue shutdown")) return;

	// An asynchronous Signal can fail after ExecuteCommandLists. Use private shutdown markers
	// without advancing the application fences past unsubmitted packets.
	Microsoft::WRL::ComPtr<ID3D12Fence> marker;
	HRESULT result = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&marker));
	uint64_t value = 0;
	const auto drain = [&](const auto& queue)
	{
		if (!queue || FAILED(result)) return;
		// Wait before reusing this marker on a different timeline.
		result = queue->getD3D12CommandQueue()->Signal(marker.Get(), ++value);
		if (SUCCEEDED(result)) result = marker->SetEventOnCompletion(value, nullptr);
	};
	drain(direct_queue_);
	drain(compute_queue_);
	drain(copy_queue_);
	if (FAILED(result) && !observeDeviceRemoval("shutdown fence"))
	{
		// Shutdown only. Neither the submission path nor a native fence can prove safe release.
		LOG_ERROR("D3D12", "Shutdown fence failed (HRESULT 0x{:08X}). Removing the unusable device.", static_cast<uint32_t>(result));
		stopSubmission();
		device_->RemoveDevice();
	}
}


#ifdef BOREAL_PROFILING
void D3D12RenderDevice::collectGpuTimings()
{
	direct_queue_->collectCompleted();
	compute_queue_->collectCompleted();
	copy_queue_->collectCompleted();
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
		// Refresh the allocator's cached OS budget even when allocation traffic is low.
		allocator_->SetCurrentFrameIndex(++budget_sample_index_);
		D3D12MA::Budget local{}, non_local{};
		allocator_->GetBudget(&local, &non_local);
		video_memory_statistics_.local = { local.UsageBytes, local.BudgetBytes, local.BudgetBytes != 0 };
		video_memory_statistics_.non_local = { non_local.UsageBytes, non_local.BudgetBytes, non_local.BudgetBytes != 0 };
		next_video_memory_sample_ms_ = now_ms + 250;
	}
	return video_memory_statistics_;
}


#ifndef BOREAL_DEPLOY
void D3D12RenderDevice::reloadChangedShaders()
{
	static_cast<D3D12PipelineStateManager&>(*pipeline_state_manager_).reloadChangedShaders();
}


bool D3D12RenderDevice::pollShaderReload()
{
	return static_cast<D3D12PipelineStateManager&>(*pipeline_state_manager_).pollShaderReload();
}


void D3D12RenderDevice::cancelShaderReload()
{
	static_cast<D3D12PipelineStateManager&>(*pipeline_state_manager_).cancelShaderReload();
}


GpuAllocatorStatistics D3D12RenderDevice::getGpuAllocatorStatistics() const
{
	D3D12MA::TotalStatistics stats{};
	allocator_->CalculateStatistics(&stats);
	const auto summarize = [](const D3D12MA::DetailedStatistics& heap)
	{
		const auto& values = heap.Stats;
		return GpuHeapStatistics{ values.AllocationBytes, values.BlockBytes, values.AllocationCount, values.BlockCount };
	};
	return {
		summarize(stats.HeapType[D3D12_HEAP_TYPE_DEFAULT - 1]),
		summarize(stats.HeapType[D3D12_HEAP_TYPE_UPLOAD - 1]),
		summarize(stats.HeapType[D3D12_HEAP_TYPE_READBACK - 1]),
		summarize(stats.Total)
	};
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


void D3D12RenderDevice::reclaimShaderDescriptors()
{
	cbv_srv_uav_descriptor_heap_->reclaim(ECommandListType::kDirect, direct_queue_->completedFence());
	cbv_srv_uav_descriptor_heap_->reclaim(ECommandListType::kCompute, compute_queue_->completedFence());
}


D3D12ShaderVisibleDescriptorHeap::Allocation D3D12RenderDevice::allocateShaderDescriptors(
	uint32_t count, D3D12ShaderVisibleDescriptorHeap::Exhaustion* exhaustion)
{
	D3D12ShaderVisibleDescriptorHeap& heap = *cbv_srv_uav_descriptor_heap_;
	const bool fits_heap = count <= heap.getCapacity();
	D3D12ShaderVisibleDescriptorHeap::Allocation allocation = heap.allocate(count, fits_heap ? nullptr : exhaustion);
	if (!allocation.isValid() && fits_heap)
	{
		reclaimShaderDescriptors();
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


#ifdef BOREAL_PROFILING
void D3D12RenderDevice::profileResource(
	ID3D12Resource& resource, const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE heap, uint64_t size) const
{
	// Keep Tracy allocation events paired with native resource lifetime, including retained uploads.
	const auto marker = Microsoft::WRL::Make<ResourceProfileMarker>(*profiler_, getResourceMemoryPool(desc, heap), size);
	if (marker)
	{
		D3D12_ASSERT_RETURN_VOID(resource.SetPrivateDataInterface(kMemoryProfileData, marker.Get()), "Failed to attach memory profiling data");
	}
}
#endif


#ifndef BOREAL_DEPLOY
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
	waitForShutdown();
	if (resource_manager_)
	{
		// Pass destructors still need access to the device and its resource manager.
		resource_manager_->deferredReleases().drainAfterIdle();
	}
	pipeline_state_manager_.reset();
	// The worker borrows native lists, fences and queues. Join it while all three pools are alive.
	submission_thread_.reset();
	direct_queue_.reset();
	compute_queue_.reset();
	copy_queue_.reset();
	resource_manager_.reset();
	cbv_srv_uav_descriptor_heap_.reset();
	cbv_srv_uav_cpu_descriptor_heap_.reset();
	dsv_descriptor_heap_.reset();
	rtv_descriptor_heap_.reset();

	D3D12_SAFE_RELEASE(dispatch_signature_);
	D3D12_SAFE_RELEASE(draw_indexed_signature_);
	allocator_.Reset();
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

	D3D12_RESOURCE_DESC desc = {};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
	desc.Height = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	D3D12Resource readback;
	if (!allocateResource(readback, D3D12_HEAP_TYPE_READBACK, desc, D3D12_RESOURCE_STATE_COPY_DEST)) return 0.0f;

	auto* list = acquireCommandList(ECommandListType::kDirect, "Read viewport object ID");
	if (!list) return 0.0f;
	auto& commands = static_cast<D3D12CommandList&>(*list);
	D3D12_TEXTURE_COPY_LOCATION source = {};
	const auto& source_texture = static_cast<const D3D12Texture&>(texture);
	source.pResource = source_texture.getResource();
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	D3D12_TEXTURE_COPY_LOCATION destination = {};
	destination.pResource = readback.get();
	destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	destination.PlacedFootprint.Footprint = { DXGI_FORMAT_R32_FLOAT, 1, 1, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT };
	const D3D12_BOX box = { x, y, 0, x + 1, y + 1, 1 };
	commands.transitionTexture(texture, EResourceState::kShaderResource, EResourceState::kCopySrc);
	commands.getD3D12CommandList()->CopyTextureRegion(&destination, 0, 0, 0, &source, &box);
	commands.transitionTexture(texture, EResourceState::kCopySrc, EResourceState::kShaderResource);
	// Picking submits after the frame fence. Keep both allocations alive if the CPU wait fails.
	commands.retainUploadResource(source_texture.resource_);
	commands.retainUploadResource(readback);
	if (!submitCommandList(commands)) return 0.0f;
	const auto fence = executeCommandLists(ECommandListType::kDirect);
	if (!fence.valid() || !waitForFence(fence))
	{
		LOG_ERROR("D3D12", "Skipping viewport picking after a failed readback at Direct fence {}.", fence.value);
		return 0.0f;
	}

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
