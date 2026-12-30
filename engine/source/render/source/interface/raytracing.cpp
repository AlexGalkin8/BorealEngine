#include <engine/render/interface/raytracing.h>

#include "d3d12/d3d12radeonrays.hpp"


namespace render {

std::unique_ptr<IRayTracing> IRayTracing::create(IRenderDevice& device)
{
	return D3D12RadeonRays::create(device);
}

}  // namespace render
