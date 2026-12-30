// CPU only. Exercise the real HRESULT macros without creating a graphics device.
#include <windows.h>

#include <cstdio>
#include <string>
#include <string_view>

namespace {

int calls = 0;
int labels = 0;
int errors = 0;
int breaks = 0;
bool valid = true;
bool check_device = false;
std::string last_message;

}  // namespace

// Count the debug break without interrupting an unattended test.
#define DebugBreak() (++breaks)
#include "interface/d3d12/d3d12common.hpp"
#undef DebugBreak
#include "interface/d3d12/d3d12devicediagnostics.hpp"


void logging::write(ELogLevel level, std::string_view category, std::string_view message, const std::source_location& location)
{
	++errors;
	if (check_device)
	{
		valid &= level == ELogLevel::kError && (category == "D3D12" || category == "D3D12SwapChain");
		last_message = message;
		return;
	}
	valid &= level == ELogLevel::kError && category == "D3D12";
	valid &= std::string_view(location.file_name()).ends_with("d3d12diagnosticscheck.cpp") && location.line() > 0;
	valid &= message.find("HRESULT 0x8007000E") != std::string_view::npos;
	valid &= message.find("invoke(result)") != std::string_view::npos;
	valid &= (message.find("Simulated allocation") != std::string_view::npos) == (errors == 1);
	SetLastError(ERROR_INVALID_DATA);
}


namespace {

HRESULT invoke(HRESULT result)
{
	++calls;
	SetLastError(ERROR_ACCESS_DENIED);
	return result;
}


std::string label()
{
	++labels;
	return "Simulated allocation";
}


int value(HRESULT result)
{
	D3D12_ASSERT_RETURN(invoke(result), -1, label());
	return 42;
}


int* pointer(HRESULT result)
{
	D3D12_ASSERT_RETURN_NULL(invoke(result));
	return &calls;
}


void record(HRESULT result, bool& recorded)
{
	D3D12_ASSERT_RETURN_VOID(invoke(result));
	recorded = true;
}


void report(HRESULT result)
{
	D3D12_ASSERT(invoke(result));
}

}  // namespace


int main()
{
	bool recorded = false;
	if (value(S_OK) != 42 || pointer(S_FALSE) != &calls) return 1;
	record(S_OK, recorded);
	report(S_FALSE);
	if (!recorded || calls != 4 || errors || labels || breaks) return 2;

	recorded = false;
	if (value(E_OUTOFMEMORY) != -1 || GetLastError() != ERROR_ACCESS_DENIED) return 3;
	if (pointer(E_OUTOFMEMORY) || GetLastError() != ERROR_ACCESS_DENIED) return 4;
	record(E_OUTOFMEMORY, recorded);
	if (recorded || GetLastError() != ERROR_ACCESS_DENIED) return 5;
	report(E_OUTOFMEMORY);
	if (GetLastError() != ERROR_ACCESS_DENIED || calls != 8 || labels != 1 || errors != 4 || !valid) return 6;
#ifdef BOREAL_DEBUG
	if (breaks != 4) return 7;
#else
	if (breaks) return 8;
#endif
	const auto contains = [](std::string_view text) { return last_message.find(text) != std::string::npos; };
	check_device = true;
	errors = 0;
	render::D3D12DeviceDiagnostics device;
	device.idleWait(true, true, true);
	if (device.deviceRemoved(S_OK, "startup") || errors) return 9;
	for (int i = 0; i < 10; ++i) device.idleWait(false, true, true);
	if (errors != 1 || !contains("Direct false, Compute true, Copy true")) return 10;
	device.idleWait(false, false, true);
	if (errors != 2 || !contains("Compute false")) return 11;
	device.idleWait(true, true, true);
	device.idleWait(false, false, true);
	if (errors != 3) return 12;

	if (!device.deviceRemoved(DXGI_ERROR_DEVICE_HUNG, "Direct fence polling")) return 13;
	if (!device.deviceRemoved(DXGI_ERROR_DEVICE_HUNG, "queue shutdown")) return 14;
	if (errors != 4 || !contains("Direct fence polling") || !contains("0x887A0006")) return 15;
	render::D3D12DeviceDiagnostics other;
	other.presentFailed(DXGI_ERROR_DEVICE_REMOVED, DXGI_ERROR_DEVICE_RESET);
	if (!other.deviceRemoved(DXGI_ERROR_DEVICE_RESET, "queue shutdown") || errors != 5 || !valid) return 16;
	if (!contains("0x887A0005") || !contains("0x887A0007")) return 17;
	device.presentFailed(DXGI_ERROR_DEVICE_REMOVED, DXGI_ERROR_DEVICE_HUNG);
	other.presentFailed(DXGI_ERROR_DEVICE_REMOVED, DXGI_ERROR_DEVICE_RESET);
	if (errors != 5 || !device.removalReported() || !other.removalReported()) return 18;
	render::D3D12DeviceDiagnostics healthy;
	healthy.presentFailed(E_FAIL, S_OK);
	if (errors != 6 || healthy.removalReported() || !valid) return 19;
	if (!healthy.shouldReportOutOfMemory(10) || healthy.shouldReportOutOfMemory(10) || healthy.shouldReportOutOfMemory(1009)) return 20;
	if (!healthy.shouldReportOutOfMemory(1010) || healthy.removalReported()) return 21;
	std::puts("D3D12 diagnostics passed (CPU only).");
	return 0;
}
