#include "raytracingresources.hpp"
#include "raytracingscene.hpp"

#include "interface/renderdevice.h"
#include "rendermeshcache.hpp"

#include <engine/core/utility/assert.h>

#include <algorithm>
#include <utility>


namespace render {

bool RayTracingResources::Buffers::CachedBlas::matches(const RenderMesh& mesh, const std::vector<uint32_t>& current_indices) const
{
	return vertex_id && index_id && mesh.vertex_buffer && mesh.index_buffer &&
		vertex_id == mesh.vertex_buffer->getID() && index_id == mesh.index_buffer->getID() && indices == current_indices;
}


RayTracingResources::Buffers::Buffers(GpuResourceManager& manager, IRayTracing& tracer)
	: manager_(manager)
	, tracer_(tracer)
{
}


RayTracingResources::Buffers::~Buffers()
{
	if (registered_bvh)
	{
		tracer_.releaseScene(*registered_bvh);
	}
}


IBuffer* RayTracingResources::Buffers::allocate(size_t size, uint32_t stride, EBufferUsage usage, const char* name)
{
	if (size == 0)
	{
		return nullptr;
	}
	auto buffer = manager_.createUniqueBuffer({ size, 0, stride, usage }, EGpuMemoryGroup::kBVH);
	if (!buffer)
	{
		return nullptr;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
	return buffers_.emplace_back(std::move(buffer)).get();
}

void RayTracingResources::Buffers::transferTo(Buffers& destination, IBuffer& buffer)
{
	const auto owner = std::find_if(buffers_.begin(), buffers_.end(), [&buffer](const UniqueBuffer& entry) {
		return entry.get() == &buffer;
	});
	ASSERT_MSG_RETURN_VOID(owner != buffers_.end(), "Cannot transfer an unowned ray tracing buffer");
	if (this != &destination)
	{
		destination.buffers_.push_back(std::move(*owner));
		buffers_.erase(owner);
	}
}


bool RayTracingResources::Build::prepareSurfaces(RayTracingGeometry& geometry, const RayTracingGeometry::Options& options,
	RayTracingSceneGeometry& next)
{
	constexpr auto structured = EBufferUsage::kStructured;
	constexpr auto uav = EBufferUsage::kUnorderedAccess;
	auto& surfaces = geometry.surfaces;
	surface->surface_offsets = std::move(surfaces.surface_offsets);
	auto& vertex_owner = options.white_texture ? *surface : *temporary;
	const bool need_world_vertices = options.white_texture || !options.instanced;
	world_vertices = need_world_vertices
		? vertex_owner.allocate(geometry.vertices.size() * sizeof(geometry.vertices.front()), sizeof(math::Vector3),
			structured | uav, "RaySceneVertices") : nullptr;
	if (need_world_vertices && !world_vertices)
	{
		return false;
	}
	next.textures = std::move(surfaces.textures);
	if (options.white_texture)
	{
		next.vertices = world_vertices;
		next.triangles = surface->allocate(surfaces.triangles.size() * sizeof(RayTracingMaterials::SurfaceTriangle),
			sizeof(RayTracingMaterials::SurfaceTriangle), structured, "RaySceneTriangles");
		const bool can_update_surfaces = options.track_surface_offsets;
		next.materials = surface->allocate(surfaces.materials.size() * sizeof(RayTracingMaterials::SurfaceMaterial),
			sizeof(RayTracingMaterials::SurfaceMaterial),
			can_update_surfaces ? structured | uav : structured, "RaySceneMaterials");
		next.surface_vertices = surface->allocate(surfaces.surface_vertices.size() * sizeof(RayTracingMaterials::SurfaceVertex),
			sizeof(RayTracingMaterials::SurfaceVertex), structured,
			"RaySceneSurfaceVertices");
		if (!next.triangles || !next.materials || !next.surface_vertices)
		{
			return false;
		}
	}
	return true;
}


bool RayTracingResources::Build::uploadSurfaces(ICommandList& commands, const RayTracingGeometry& geometry,
	const RayTracingSceneGeometry& next, EResourceState vertex_state) const
{
	const auto& surfaces = geometry.surfaces;
	return (!world_vertices || upload(commands, *world_vertices, geometry.vertices, vertex_state)) &&
		(!next.vertices || (upload(commands, *next.triangles, surfaces.triangles) && upload(commands, *next.materials, surfaces.materials) &&
			upload(commands, *next.surface_vertices, surfaces.surface_vertices)));
}


RayTracingResources::RayTracingResources(IRenderDevice& device, IRayTracing& tracer)
	: device_(device)
	, tracer_(tracer)
{
}


RayTracingResources::~RayTracingResources()
{
	if (last_fence_)
	{
		device_.waitForDirectQueue(last_fence_);
	}
}


RayTracingResources::Build RayTracingResources::beginBuild()
{
	auto& manager = device_.getResourceManager();
	return { std::make_unique<Buffers>(manager, tracer_), std::make_unique<Buffers>(manager, tracer_),
		std::make_unique<Buffers>(manager, tracer_) };
}


void RayTracingResources::submit(ICommandList& commands, Build build, Result result)
{
	device_.submitCommandList(commands);
	// Even a failed build may have recorded uploads or partial BLAS work.
	retire(std::move(build.temporary));
	if (result == Result::kFailed)
	{
		retire(std::move(build.hierarchy));
		retire(std::move(build.surface));
		return;
	}
	if (result == Result::kReplaceHierarchy)
	{
		retire(std::move(hierarchy_));
		hierarchy_ = std::move(build.hierarchy);
	}
	retire(std::move(surface_));
	surface_ = std::move(build.surface);
}


void RayTracingResources::retire(std::unique_ptr<Buffers> buffers)
{
	if (buffers)
	{
		retired_.push_back({ std::move(buffers) });
	}
}


void RayTracingResources::clear()
{
	retire(std::move(hierarchy_));
	retire(std::move(surface_));
}


void RayTracingResources::recordSubmission(FenceValue fence)
{
	tracer_.recordSubmission(fence);
	if (fence != 0)
	{
		last_fence_ = fence;
		for (auto& entry : retired_)
		{
			if (entry.fence == 0)
			{
				entry.fence = fence;
			}
		}
	}
	std::erase_if(retired_, [this](const auto& entry)
	{
		return entry.fence != 0 && device_.isDirectQueueComplete(entry.fence);
	});
}

}  // namespace render
