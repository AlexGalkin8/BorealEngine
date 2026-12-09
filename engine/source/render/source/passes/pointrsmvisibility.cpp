#include "pointrsmvisibility.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/math/aabb.h>

#include <algorithm>
#include <cmath>
#include <cstdint>


namespace render {

namespace {

constexpr uint32_t kRsmLeafTriangleCount = 4;
constexpr uint32_t kRsmLeafCountShift = 28;
constexpr uint64_t kRsmMaxTriangleCount = uint64_t{ 1 } << kRsmLeafCountShift;

struct RsmNode
{
	math::Vector3 bounds_min;
	uint32_t escape_index;
	math::Vector3 bounds_max;
	uint32_t triangle_info;
};

struct RsmTriangle
{
	math::Vector3 position;
	math::Vector3 edge_1;
	math::Vector3 edge_2;
};

struct BuildTriangle
{
	RsmTriangle triangle;
	math::AABB bounds;
	math::Vector3 center;
};

static_assert(sizeof(RsmNode) == 32 && sizeof(RsmTriangle) == 36);


bool isFinitePosition(const math::Vector3& position)
{
	return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
}


bool appendWorldTriangles(const asset::LoadedMeshData& mesh, const math::Matrix4x4& world, std::vector<BuildTriangle>& triangles)
{
	if (mesh.indices.size() / 3 > kRsmMaxTriangleCount - triangles.size())
	{
		LOG_ERROR("Point light RSM", "The occluder geometry exceeds the RSM triangle index limit.");
		return false;
	}

	std::vector<math::Vector3> positions;
	positions.reserve(mesh.vertices.size());
	for (const asset::LoadedMeshData::Vertex& vertex : mesh.vertices)
	{
		const math::Vector4 local = { vertex.position[0], vertex.position[1], vertex.position[2], 1.0f };
		const math::Vector4 position = world * local;
		positions.emplace_back(position.x, position.y, position.z);
	}

	for (size_t index = 0; index + 2 < mesh.indices.size(); index += 3)
	{
		const uint32_t a = mesh.indices[index];
		const uint32_t b = mesh.indices[index + 1];
		const uint32_t c = mesh.indices[index + 2];
		ASSERT_MSG_RETURN(a < positions.size() && b < positions.size() && c < positions.size(), false, "Invalid RSM triangle index");
		const math::Vector3& p0 = positions[a];
		const math::Vector3& p1 = positions[b];
		const math::Vector3& p2 = positions[c];
		const RsmTriangle triangle = { p0, p1 - p0, p2 - p0 };
		if (!isFinitePosition(p0) || !isFinitePosition(p1) || !isFinitePosition(p2) || triangle.edge_1.cross(triangle.edge_2).lengthSq() == 0.0f)
		{
			continue;
		}

		math::AABB bounds(p0, p0);
		bounds.expand(p1);
		bounds.expand(p2);
		triangles.push_back({ triangle, bounds, bounds.center() });
	}
	return true;
}


void appendBvhNodes(std::vector<RsmNode>& nodes, std::span<BuildTriangle> triangles, uint32_t first_triangle)
{
	math::AABB bounds;
	math::AABB centers;
	for (const BuildTriangle& triangle : triangles)
	{
		bounds.expand(triangle.bounds);
		centers.expand(triangle.center);
	}

	const size_t node_index = nodes.size();
	nodes.push_back({ bounds.min, 0, bounds.max, 0 });
	const uint32_t triangle_count = static_cast<uint32_t>(triangles.size());
	if (triangle_count <= kRsmLeafTriangleCount)
	{
		nodes[node_index].triangle_info = (triangle_count << kRsmLeafCountShift) | first_triangle;
	}
	else
	{
		const math::Vector3 size = centers.size();
		const uint32_t horizontal_axis = size.x < size.z ? 2u : 0u;
		const uint32_t axis = size[horizontal_axis] < size.y ? 1u : horizontal_axis;
		const uint32_t middle = triangle_count / 2;
		std::nth_element(triangles.begin(), triangles.begin() + middle, triangles.end(), [axis](const BuildTriangle& a, const BuildTriangle& b)
		{
			return a.center[axis] < b.center[axis];
		});

		appendBvhNodes(nodes, triangles.first(middle), first_triangle);
		appendBvhNodes(nodes, triangles.subspan(middle), first_triangle + middle);
	}

	// Depth-first order lets the shader skip a whole subtree without a traversal stack.
	nodes[node_index].escape_index = static_cast<uint32_t>(nodes.size());
}


template <typename T>
IBuffer* createStructuredBuffer(GpuResourceManager& resources, const std::vector<T>& records)
{
	IBuffer::Desc desc = {};
	desc.size = sizeof(T) * records.size();
	desc.stride = sizeof(T);
	desc.usage = EBufferUsage::kStructured;
	return resources.createBuffer(desc);
}

}  // namespace


PointRsmVisibility::PointRsmVisibility(IRenderDevice& render_device)
	: render_device_(render_device)
{}


const IBuffer& PointRsmVisibility::getNodes() const
{
	return *active_.nodes;
}


const IBuffer& PointRsmVisibility::getTriangles() const
{
	return *active_.triangles;
}


bool PointRsmVisibility::update(std::span<const StaticMeshDraw> draws)
{
	std::erase_if(retired_, [this](const Buffers& buffers)
	{
		if (!render_device_.isDirectQueueComplete(buffers.last_use))
		{
			return false;
		}
		releaseBuffers(buffers);
		return true;
	});

	pending_sources_.clear();
	for (const StaticMeshDraw& draw : draws)
	{
		if (draw.mesh.alpha_mode == asset::EAlphaMode::kOpaque && draw.mesh.source_mesh && !draw.instance_buffer)
		{
			pending_sources_.push_back({ draw.mesh.source_mesh, draw.world });
		}
	}
	if (active_.nodes && sources_ == pending_sources_)
	{
		return true;
	}

	PROFILE_CPU("Build RSM visibility BVH");
	std::vector<BuildTriangle> build_triangles;
	for (const Source& source : pending_sources_)
	{
		if (!appendWorldTriangles(*source.mesh, source.world, build_triangles))
		{
			return false;
		}
	}

	std::vector<RsmTriangle> triangles;
	std::vector<RsmNode> nodes;
	if (build_triangles.empty())
	{
		// Keep both SRVs valid even when the scene contains no supported occluders.
		nodes.push_back({ {}, 1, {}, 0 });
		triangles.emplace_back();
	}
	else
	{
		appendBvhNodes(nodes, build_triangles, 0);
		triangles.reserve(build_triangles.size());
		for (const BuildTriangle& triangle : build_triangles)
		{
			triangles.push_back(triangle.triangle);
		}
	}

	GpuResourceManager& resources = render_device_.getResourceManager();
	Buffers replacement;
	replacement.nodes = createStructuredBuffer(resources, nodes);
	if (replacement.nodes)
	{
		replacement.triangles = createStructuredBuffer(resources, triangles);
	}
	if (!replacement.triangles)
	{
		releaseBuffers(replacement);
		LOG_ERROR("Point light RSM", "Failed to allocate the occluder BVH.");
		return false;
	}

	SET_RENDER_OBJECT_DEBUG_NAME(*replacement.nodes, "PointRsmBvhNodes");
	SET_RENDER_OBJECT_DEBUG_NAME(*replacement.triangles, "PointRsmBvhTriangles");
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Upload point RSM BVH");
	const bool uploaded = commands.uploadBuffer(*replacement.nodes, nodes.data(), replacement.nodes->getDesc().size) &&
		commands.uploadBuffer(*replacement.triangles, triangles.data(), replacement.triangles->getDesc().size);
	render_device_.submitCommandList(commands);
	if (!uploaded)
	{
		releaseBuffers(replacement);
		LOG_ERROR("Point light RSM", "Failed to upload the occluder BVH.");
		return false;
	}

	if (active_.nodes)
	{
		if (active_.last_use != 0 && !render_device_.isDirectQueueComplete(active_.last_use))
		{
			retired_.push_back(active_);
		}
		else
		{
			releaseBuffers(active_);
		}
	}
	active_ = replacement;
	sources_.swap(pending_sources_);
	++revision_;
	return true;
}


void PointRsmVisibility::recordSubmission(FenceValue fence)
{
	active_.last_use = std::max(active_.last_use, fence);
}


PointRsmVisibility::~PointRsmVisibility()
{
	FenceValue last_use = active_.last_use;
	for (const Buffers& buffers : retired_)
	{
		last_use = std::max(last_use, buffers.last_use);
	}
	if (last_use != 0 && !render_device_.isDirectQueueComplete(last_use))
	{
		render_device_.waitForDirectQueue(last_use);
	}

	releaseBuffers(active_);
	for (const Buffers& buffers : retired_)
	{
		releaseBuffers(buffers);
	}
}


void PointRsmVisibility::releaseBuffers(const Buffers& buffers)
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	if (buffers.nodes)
	{
		resources.releaseBuffer(*buffers.nodes);
	}
	if (buffers.triangles)
	{
		resources.releaseBuffer(*buffers.triangles);
	}
}

}  // namespace render
