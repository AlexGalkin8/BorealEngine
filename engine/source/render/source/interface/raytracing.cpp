#include <engine/render/interface/raytracing.h>

#include "d3d12/d3d12radeonrays.hpp"

#include <engine/core/utility/log.h>


namespace render {

std::unique_ptr<IRayTracing> IRayTracing::create(IRenderDevice& device)
{
	auto tracer = D3D12RadeonRays::create(device);
	if (!tracer)
	{
		LOG_WARNING("Radeon Rays", "Runtime unavailable. Build it with engine/third_party/radeonrays/build.ps1.");
	}
	return tracer;
}

}  // namespace render
