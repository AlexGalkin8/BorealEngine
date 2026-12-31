#pragma once

#include <engine/render/raytracingbackend.h>

#include <cstdlib>
#include <optional>
#include <string_view>


namespace render {

constexpr std::optional<ERayTracingRequest> parseRayTracingRequest(std::string_view value)
{
	if (value.empty()) return kDefaultRayTracingRequest;
	if (value == "software") return ERayTracingRequest::kSoftware;
	if (value == "auto") return ERayTracingRequest::kAuto;
	if (value == "dxr") return ERayTracingRequest::kDxr;
	return std::nullopt;
}

inline std::optional<ERayTracingRequest> readRayTracingRequest()
{
	char mode[16]{};
	size_t size = 0;
	if (getenv_s(&size, mode, sizeof(mode), "BOREAL_RAY_TRACING") != 0) return std::nullopt;
	return parseRayTracingRequest(mode);
}

constexpr const char* dxrSupportFailure(const RayTracingDeviceSupport& device)
{
	if (!device.tier_query_succeeded) return "DXR tier query failed";
	if (device.dxr_tier == 0) return "Device does not support DXR";
	if (device.dxr_tier < 11) return "Inline tracing requires DXR Tier 1.1 or later";
	if (!device.shader_model_query_succeeded) return "Shader Model query failed";
	if (!device.shader_model_6_6) return "The engine requires Shader Model 6.6";
	if (!device.build_interfaces) return "DXR build interfaces are unavailable";
	return "";
}

// Publish a DXR tracer only when its query and surface update pipelines are ready.
template<typename CreateDxr, typename CreateSoftware>
auto createRayTracingBackend(const RayTracingDeviceSupport& device, RayTracingSelection& selection,
	CreateDxr create_dxr, CreateSoftware create_software) -> decltype(create_software())
{
	selection.active = ERayTracingBackend::kUnavailable;
	selection.dxr_failure.clear();
	if (selection.requested != ERayTracingRequest::kSoftware)
	{
		selection.dxr_failure = dxrSupportFailure(device);
		if (selection.dxr_failure.empty())
		{
			if (auto tracer = create_dxr(selection.dxr_failure))
			{
				selection.active = ERayTracingBackend::kDxr;
				return tracer;
			}
			if (selection.dxr_failure.empty()) selection.dxr_failure = "DXR initialization failed";
		}
		if (selection.requested == ERayTracingRequest::kDxr) return {};
	}

	auto tracer = create_software();
	if (tracer) selection.active = ERayTracingBackend::kSoftware;
	return tracer;
}

}  // namespace render
