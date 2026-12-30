#pragma once

#include <engine/core/utility/log.h>

#include <windows.h>
#include <atomic>
#include <cstdint>


namespace render {

// Several owners may observe the same failed submission while draining a device.
// A removed device can no longer signal fences, but its submission worker still needs to drain.
class D3D12DeviceDiagnostics
{
public:
	bool removalReported() const { return removal_reported_.test(std::memory_order_relaxed); }

	bool deviceRemoved(HRESULT reason, std::string_view operation)
	{
		if (SUCCEEDED(reason)) return false;
		if (!removal_reported_.test_and_set(std::memory_order_relaxed))
		{
			LOG_ERROR("D3D12", "Device removed during {} (HRESULT 0x{:08X}).", operation, static_cast<uint32_t>(reason));
		}
		return true;
	}

	void presentFailed(HRESULT result, HRESULT reason)
	{
		if (FAILED(reason) && removal_reported_.test_and_set(std::memory_order_relaxed)) return;
		LOG_ERROR("D3D12SwapChain", "Present failed (HRESULT 0x{:08X}, device status 0x{:08X}).",
			static_cast<uint32_t>(result), static_cast<uint32_t>(reason));
	}

	// Keep a persistent allocation failure from logging once per resource per frame.
	bool shouldReportOutOfMemory(uint64_t now_ms)
	{
		auto next = next_memory_report_ms_.load(std::memory_order_relaxed);
		return now_ms >= next && next_memory_report_ms_.compare_exchange_strong(next, now_ms + 1000, std::memory_order_relaxed);
	}

	void idleWait(bool direct, bool compute, bool copy)
	{
		const uint8_t failures = (!direct ? 1 : 0) | (!compute ? 2 : 0) | (!copy ? 4 : 0);
		if (idle_failures_.exchange(failures, std::memory_order_relaxed) != failures && failures)
		{
			LOG_ERROR("D3D12", "GPU idle wait failed (Direct {}, Compute {}, Copy {}).", direct, compute, copy);
		}
	}

private:
	std::atomic_flag removal_reported_{};
	std::atomic<uint8_t> idle_failures_ = 0;
	std::atomic<uint64_t> next_memory_report_ms_ = 0;
};

}  // namespace render
