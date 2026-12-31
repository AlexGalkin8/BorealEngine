#include "d3d12raysurfaceupdate.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12raypipelines.hpp"
#include "raytracing/raytracingmaterials.hpp"

#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/interface/raytracing.h>

#include <algorithm>


namespace render {

bool validateRaySurfaceUpdates(const RayTracingSurfaceUpdates& surfaces, std::span<const RayTracingInstanceHitRemap> remap)
{
	const auto& vertices = surfaces.vertices.getDesc();
	const auto& triangles = surfaces.triangles.getDesc();
	const auto& materials = surfaces.materials.getDesc();
	constexpr auto uav = EBufferUsage::kUnorderedAccess;
	if (vertices.stride != sizeof(math::Vector3) || triangles.stride != sizeof(RayTracingMaterials::SurfaceTriangle) ||
		materials.stride != sizeof(RayTracingMaterials::SurfaceMaterial) || (vertices.usage & uav) != uav || (materials.usage & uav) != uav)
	{
		return false;
	}
	for (const RayTracingSurfaceUpdate& draw : surfaces.draws)
	{
		if (draw.instance >= remap.size() || !draw.vertex_buffer || draw.vertex_stride < 3 * sizeof(float) ||
			draw.vertex_stride % sizeof(float) != 0 || draw.vertex_buffer->getDesc().size > UINT32_MAX)
		{
			return false;
		}
		const auto& range = remap[draw.instance];
		const size_t end = size_t{ range.first_triangle } + range.triangle_count;
		if (range.uses_primitive_remap || !range.triangle_count || end > triangles.size / triangles.stride ||
			end > vertices.size / vertices.stride / 3)
		{
			return false;
		}
	}
	return true;
}


void recordRaySurfaceUpdates(D3D12CommandList& commands, IPipelineState& pipeline, const RayTracingSurfaceUpdates& surfaces,
	std::span<const RayTracingInstance> instances, std::span<const RayTracingInstanceHitRemap> remap)
{
	PROFILE_GPU(commands, "Update moved ray tracing surfaces");
	using State = EResourceState;
	commands.transitionBuffer(surfaces.triangles, State::kCommon, State::kShaderResource);
	commands.transitionBuffer(surfaces.vertices, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(surfaces.materials, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(pipeline);
	auto* native = commands.getD3D12CommandList();
	native->SetComputeRootShaderResourceView(2, getBufferGpuAddress(surfaces.triangles));
	native->SetComputeRootUnorderedAccessView(3, getBufferGpuAddress(surfaces.vertices));
	native->SetComputeRootUnorderedAccessView(4, getBufferGpuAddress(surfaces.materials));

	// Draws write disjoint triangle and material ranges. Mesh vertex buffers promote to read-only use.
	constexpr uint32_t kGroupSize = 64;
	constexpr uint32_t kMaxTriangles = kGroupSize * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
	for (const RayTracingSurfaceUpdate& draw : surfaces.draws)
	{
		const auto& range = remap[draw.instance];
		native->SetComputeRootShaderResourceView(1, getBufferGpuAddress(*draw.vertex_buffer));
		const auto& m = instances[draw.instance].world;
		const float rows[] = { m.m00, m.m01, m.m02, m.m03, m.m10, m.m11, m.m12, m.m13, m.m20, m.m21, m.m22, m.m23 };
		commands.setComputeRoot32BitConstants(0, kRaySurfaceTransformWords, rows);
		for (uint32_t offset = 0; offset < range.triangle_count;)
		{
			const uint32_t count = std::min(kMaxTriangles, range.triangle_count - offset);
			const uint32_t constants[] = { range.first_triangle, range.triangle_count, draw.vertex_stride, draw.surface_offset, offset };
			commands.setComputeRoot32BitConstants(0, kRaySurfaceRangeWords, constants, kRaySurfaceTransformWords);
			commands.dispatch((count + kGroupSize - 1) / kGroupSize, 1, 1);
			offset += count;
		}
	}
	commands.transitionBuffer(surfaces.triangles, State::kShaderResource, State::kCommon);
	commands.transitionBuffer(surfaces.vertices, State::kUnorderedAccess, State::kCommon);
	commands.transitionBuffer(surfaces.materials, State::kUnorderedAccess, State::kCommon);
}

}  // namespace render
