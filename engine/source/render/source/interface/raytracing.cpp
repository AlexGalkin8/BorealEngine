#include <engine/render/interface/raytracing.h>
#include <engine/render/interface/renderdevice.h>

#include "raytracingselection.hpp"
#include "d3d12/d3d12dxr.hpp"
#include "d3d12/d3d12radeonrays.hpp"

#include <engine/core/utility/log.h>


namespace render {

std::unique_ptr<IRayTracing> IRayTracing::create(IRenderDevice& device, RayTracingSelection* selection)
{
	RayTracingSelection defaults;
	auto& result = selection ? *selection : defaults;
	auto tracer = createRayTracingBackend(device.getInfo().ray_tracing, result,
		[&device](std::string& reason) -> std::unique_ptr<IRayTracing> { return D3D12Dxr::create(device, reason); },
		[&device]() -> std::unique_ptr<IRayTracing> { return D3D12RadeonRays::create(device); });

	const char* request = translateRayTracingRequestToString(result.requested);
	if (!tracer && result.requested == ERayTracingRequest::kDxr)
	{
		LOG_ERROR("Ray Tracing", "Requested DXR, no backend available. {}.", result.dxr_failure);
	}
	else if (!tracer)
	{
		LOG_WARNING("Ray Tracing", "Requested {}, no backend available. Radeon Rays initialization failed.{}",
			request, result.dxr_failure.empty() ? "" : " " + result.dxr_failure + ".");
	}
	else if (!result.dxr_failure.empty())
	{
		LOG_WARNING("Ray Tracing", "Requested {}, using Radeon Rays. {}.", request, result.dxr_failure);
	}
	else
	{
		LOG_INFO("Ray Tracing", "Requested {}, using {}.", request, translateRayTracingBackendToString(result.active));
	}
	return tracer;
}

}  // namespace render
