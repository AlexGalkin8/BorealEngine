#include "../../source/render/source/interface/raytracingselection.hpp"

#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>


static bool checkSelection(const render::RayTracingDeviceSupport& device, render::ERayTracingRequest request,
	render::ERayTracingBackend expected, std::string_view expected_calls, const char* dxr_error = nullptr, bool software_available = true)
{
	using namespace render;
	using Backend = ERayTracingBackend;
	RayTracingSelection selection{};
	selection.requested = request;
	std::string calls;
	const auto tracer = createRayTracingBackend(device, selection,
		[&](std::string& reason) -> std::unique_ptr<Backend>
		{
			calls += "DXR";
			if (!dxr_error) return std::make_unique<Backend>(Backend::kDxr);
			reason = dxr_error;
			return nullptr;
		},
		[&]() -> std::unique_ptr<Backend>
		{
			calls += "SW";
			if (!software_available) return nullptr;
			return std::make_unique<Backend>(Backend::kSoftware);
		});
	if (calls != expected_calls || selection.requested != request || selection.active != expected) return false;
	if (tracer ? *tracer != expected : expected != Backend::kUnavailable) return false;
	if (request == ERayTracingRequest::kSoftware || expected == Backend::kDxr) return selection.dxr_failure.empty();
	if (selection.dxr_failure.empty()) return false;
	return !dxr_error || selection.dxr_failure.find(dxr_error) != std::string::npos;
}


int main()
{
	using namespace render;
	using Request = ERayTracingRequest;
	using Backend = ERayTracingBackend;
	const RayTracingSelection defaults{};
	if (defaults.requested != Request::kAuto || defaults.active != Backend::kPending || !defaults.dxr_failure.empty()) return 1;
	if (parseRayTracingRequest("") != Request::kAuto || parseRayTracingRequest("software") != Request::kSoftware ||
		parseRayTracingRequest("auto") != Request::kAuto || parseRayTracingRequest("dxr") != Request::kDxr) return 2;
	for (const auto invalid : { "DXR", "Auto", "software ", " dxr", "dxr1", "unknown" })
	{
		if (parseRayTracingRequest(invalid)) return 3;
	}

	// Change only this test process. An unset variable selects Auto. Malformed or oversized values must still fail.
	for (const auto value : { "dxr", "software", "auto", "DXR", "dxr ", "123456789012345", "1234567890123456", "" })
	{
		if (_putenv_s("BOREAL_RAY_TRACING", value) != 0 || readRayTracingRequest() != parseRayTracingRequest(value)) return 15;
	}

	const RayTracingDeviceSupport supported{ 11, true, true, true, true };
	if (readRayTracingRequest() != defaults.requested) return 17;
	if (!checkSelection(supported, defaults.requested, Backend::kDxr, "DXR")) return 4;
	if (!checkSelection({}, defaults.requested, Backend::kSoftware, "SW")) return 18;
	if (!checkSelection(supported, Request::kSoftware, Backend::kSoftware, "SW")) return 19;
	if (!checkSelection({}, Request::kSoftware, Backend::kSoftware, "SW")) return 5;
	if (!checkSelection(supported, Request::kSoftware, Backend::kUnavailable, "SW", {}, false)) return 6;

	// A failed query must disqualify DXR even when the reported value looks sufficient.
	const RayTracingDeviceSupport unsupported[] = {
		{ 11, false, true, true, true },
		{ 0, true, true, true, true },
		{ 10, true, true, true, true },
		{ 11, true, false, true, true },
		{ 11, true, true, false, true },
		{ 11, true, true, true, false },
	};
	constexpr std::string_view diagnostics[] = {
		"tier query failed", "does not support DXR", "Tier 1.1", "Shader Model query failed", "Shader Model 6.6", "build interfaces"
	};
	static_assert(std::size(unsupported) == std::size(diagnostics));
	for (size_t i = 0; i < std::size(unsupported); ++i)
	{
		const auto& device = unsupported[i];
		if (std::string_view(dxrSupportFailure(device)).find(diagnostics[i]) == std::string_view::npos) return 16;
		if (!checkSelection(device, Request::kAuto, Backend::kSoftware, "SW")) return 7;
		if (!checkSelection(device, Request::kDxr, Backend::kUnavailable, "")) return 8;
		if (!checkSelection(device, Request::kAuto, Backend::kUnavailable, "SW", {}, false)) return 9;
	}

	for (const auto tier : { 11u, 12u })
	{
		auto device = supported;
		device.dxr_tier = tier;
		if (!checkSelection(device, Request::kAuto, Backend::kDxr, "DXR")) return 10;
		if (!checkSelection(device, Request::kDxr, Backend::kDxr, "DXR")) return 11;
	}
	// A factory can fail without a diagnostic. The selector must still explain the fallback.
	for (const auto failure : { "Missing closest-hit pipeline", "Missing visibility pipeline", "Missing surface update pipeline", "" })
	{
		if (!checkSelection(supported, Request::kAuto, Backend::kSoftware, "DXRSW", failure)) return 12;
		if (!checkSelection(supported, Request::kDxr, Backend::kUnavailable, "DXR", failure)) return 13;
		if (!checkSelection(supported, Request::kAuto, Backend::kUnavailable, "DXRSW", failure, false)) return 14;
	}

	std::puts("PASS ray tracing selection");
	return 0;
}
