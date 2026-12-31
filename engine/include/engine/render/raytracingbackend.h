#pragma once

#include <cstdint>
#include <string>


namespace render {

struct RayTracingDeviceSupport
{
	// DXR tier encoded as major * 10 + minor. A failed query is distinct from tier zero.
	uint32_t dxr_tier = 0;
	bool tier_query_succeeded = false;
	bool shader_model_query_succeeded = false;
	bool shader_model_6_6 = false;
	bool build_interfaces = false;
};

enum class ERayTracingRequest
{
	kSoftware,
	kAuto,
	kDxr
};

enum class ERayTracingBackend
{
	kPending,
	kUnavailable,
	kSoftware,
	kDxr
};

inline constexpr ERayTracingRequest kDefaultRayTracingRequest = ERayTracingRequest::kAuto;

struct RayTracingSelection
{
	ERayTracingRequest requested = kDefaultRayTracingRequest;
	ERayTracingBackend active = ERayTracingBackend::kPending;
	std::string dxr_failure;
};

constexpr const char* translateRayTracingRequestToString(ERayTracingRequest request)
{
	switch (request)
	{
	case ERayTracingRequest::kSoftware: return "Software";
	case ERayTracingRequest::kAuto: return "Auto";
	case ERayTracingRequest::kDxr: return "DXR";
	}
	return "Unknown";
}

constexpr const char* translateRayTracingBackendToString(ERayTracingBackend backend)
{
	switch (backend)
	{
	case ERayTracingBackend::kPending: return "Not initialized";
	case ERayTracingBackend::kUnavailable: return "Unavailable";
	case ERayTracingBackend::kSoftware: return "Radeon Rays";
	case ERayTracingBackend::kDxr: return "DXR";
	}
	return "Unknown";
}

}  // namespace render
