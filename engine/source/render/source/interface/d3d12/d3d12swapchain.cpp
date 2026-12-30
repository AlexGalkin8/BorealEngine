#include "d3d12swapchain.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"
#include "d3d12texture.hpp"

#include <engine/core/utility/log.h>
#include <engine/platform/framepacer.h>
#include <engine/platform/window.h>


namespace render {

std::unique_ptr<D3D12SwapChain> D3D12SwapChain::create(D3D12RenderDevice& render_device, const platform::IWindow& window)
{
	DXGI_SWAP_CHAIN_DESC1 swap_chain_desc = {};
	swap_chain_desc.BufferCount = kBackBufferCount;
	swap_chain_desc.Width = window.getWidth();
	swap_chain_desc.Height = window.getHeight();
	swap_chain_desc.Format = internal::translateTextureFormatToDxgiFormat(kBackBufferFormat);
	swap_chain_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT;
	swap_chain_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	swap_chain_desc.SampleDesc.Count = 1;

	Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain;

	D3D12_ASSERT_RETURN_NULL(
		render_device.getD3D12DxgiFactory()->CreateSwapChainForHwnd(
			render_device.getDirectCommandQueue(),
			static_cast<HWND>(window.getHandle()),
			&swap_chain_desc, nullptr, nullptr, &swap_chain));

	Microsoft::WRL::ComPtr<IDXGISwapChain3> swap_chain3;
	D3D12_ASSERT_RETURN_NULL(swap_chain.As(&swap_chain3));
	std::unique_ptr<D3D12SwapChain> result(new D3D12SwapChain(render_device, swap_chain3.Get()));
	swap_chain3.Detach();
	ASSERT_MSG_RETURN_NULL(result->acquireBackBuffers(), "Failed to acquire initial swapchain back buffers");
	return result;
}


void D3D12SwapChain::resize(uint32_t width, uint32_t height)
{
	ASSERT_MSG_RETURN_VOID(swap_chain_ != nullptr, "Resize requires a native swapchain");
	ASSERT_MSG_RETURN_VOID(width > 0 && height > 0, "Swapchain resize requires a nonzero size");

	auto& device = static_cast<D3D12RenderDevice&>(render_device_);
	if (device.hasSubmissionFailure()) return;
	DXGI_SWAP_CHAIN_DESC1 previous_desc = {};
	const HRESULT describe_result = swap_chain_->GetDesc1(&previous_desc);
	if (FAILED(describe_result))
	{
		if (device.observeDeviceRemoval("GetDesc1")) return;
		LOG_WARNING("D3D12SwapChain", "Resize to {}x{} skipped: GetDesc1 failed (HRESULT 0x{:08X}).",
			width, height, static_cast<uint32_t>(describe_result));
		return;
	}

	if (previous_desc.Width == width && previous_desc.Height == height)
	{
		if (!back_buffers_.front()) acquireBackBuffers();
		return;
	}

	// DXGI requires all application references to the old back buffers to be released.
	back_buffers_ = {};
	const HRESULT resize_result = swap_chain_->ResizeBuffers(kBackBufferCount, width, height, previous_desc.Format, previous_desc.Flags);
	if (FAILED(resize_result))
	{
		if (device.observeDeviceRemoval("ResizeBuffers")) return;
		LOG_WARNING("D3D12SwapChain", "ResizeBuffers to {}x{} failed (HRESULT 0x{:08X}). Reacquiring previous buffers.",
			width, height, static_cast<uint32_t>(resize_result));
	}

	const bool buffers_acquired = acquireBackBuffers();
	if (buffers_acquired || FAILED(resize_result) || device.hasSubmissionFailure())
	{
		return;
	}

	const HRESULT restore_result = swap_chain_->ResizeBuffers(kBackBufferCount,
		previous_desc.Width, previous_desc.Height, previous_desc.Format, previous_desc.Flags);
	if (FAILED(restore_result))
	{
		if (device.observeDeviceRemoval("restoring back buffers")) return;
		LOG_ERROR("D3D12SwapChain", "ResizeBuffers failed while restoring {}x{} (HRESULT 0x{:08X}).",
			previous_desc.Width, previous_desc.Height, static_cast<uint32_t>(restore_result));
		return;
	}
	acquireBackBuffers();
}


platform::DisplayRefresh D3D12SwapChain::getDisplayRefresh() const
{
	DXGI_FRAME_STATISTICS stats{};
	if (FAILED(swap_chain_->GetFrameStatistics(&stats)) || stats.SyncQPCTime.QuadPart <= 0) return {};

	// Convert the age of the last sync point without assuming a shared epoch with steady_clock.
	LARGE_INTEGER frequency{};
	LARGE_INTEGER counter{};
	if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&counter)) return {};
	const auto now = std::chrono::steady_clock::now();
	const auto age = counter.QuadPart - stats.SyncQPCTime.QuadPart;
	if (age < 0 || age >= frequency.QuadPart / 5) return {};

	const auto elapsed = std::chrono::nanoseconds{ age * 1'000'000'000 / frequency.QuadPart };
	return { now - elapsed, stats.SyncRefreshCount };
}


bool D3D12SwapChain::present()
{
	auto& device = static_cast<D3D12RenderDevice&>(render_device_);
	if (!device.flushSubmissions() || device.hasSubmissionFailure()) return false;
	const HRESULT result = swap_chain_->Present(1, 0);
	if (FAILED(result))
	{
		const HRESULT reason = device.getD3D12Device()->GetDeviceRemovedReason();
		if (FAILED(reason)) device.stopSubmission();
		device.diagnostics_.presentFailed(result, reason);
		return false;
	}
	return updateCurrentBackBufferIndex();
}


D3D12SwapChain::~D3D12SwapChain()
{
	D3D12_SAFE_RELEASE(swap_chain_);
}


D3D12SwapChain::D3D12SwapChain(D3D12RenderDevice& render_device, IDXGISwapChain3* swap_chain)
	: ISwapChain(render_device, {})
	, swap_chain_(swap_chain)
{
}


bool D3D12SwapChain::updateCurrentBackBufferIndex()
{
	const UINT index = swap_chain_->GetCurrentBackBufferIndex();
	if (index >= back_buffers_.size())
	{
		LOG_ERROR("D3D12SwapChain", "Invalid back buffer index {}.", index);
		return false;
	}
	current_back_buffer_index_ = index;
	return true;
}


bool D3D12SwapChain::acquireBackBuffers()
{
	std::array<std::unique_ptr<ITexture>, kBackBufferCount> back_buffers;
	for (uint32_t i = 0; i < kBackBufferCount; i++)
	{
		Microsoft::WRL::ComPtr<ID3D12Resource2> resource;
		const HRESULT acquire_result = swap_chain_->GetBuffer(i, IID_PPV_ARGS(&resource));
		if (FAILED(acquire_result))
		{
			if (static_cast<D3D12RenderDevice&>(render_device_).observeDeviceRemoval("GetBuffer")) return false;
			LOG_ERROR("D3D12SwapChain", "GetBuffer failed for back buffer {} (HRESULT 0x{:08X}).",
				i, static_cast<uint32_t>(acquire_result));
			return false;
		}

		const D3D12_RESOURCE_DESC buffer_desc = resource->GetDesc();
		ITexture::Desc texture_desc = {};
		texture_desc.width = static_cast<uint32_t>(buffer_desc.Width);
		texture_desc.height = buffer_desc.Height;
		texture_desc.format = kBackBufferFormat;

		back_buffers[i] = D3D12Texture::createBackBuffer(
			static_cast<D3D12RenderDevice&>(render_device_), texture_desc, resource.Get());
		if (!back_buffers[i])
		{
			LOG_ERROR("D3D12SwapChain", "Failed to create views for back buffer {}.", i);
			return false;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*back_buffers[i], "BackBuffer_{}", i);
	}

	if (!updateCurrentBackBufferIndex()) return false;
	back_buffers_ = std::move(back_buffers);
	return true;
}


void D3D12SwapChain::setGpuDebugName()
{
}

}  // namespace render
