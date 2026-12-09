#include "pointrsmvisibility.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"

#include <engine/core/utility/log.h>
#include <engine/geometry/bvh.h>

#include <algorithm>
#include <cstdint>


namespace render {

namespace {

template <typename T>
IBuffer* createStructuredBuffer(GpuResourceManager& resources, std::span<const T> records)
{
	IBuffer::Desc desc = {};
	desc.size = records.size_bytes();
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


bool PointRsmVisibility::update(const std::shared_ptr<const geometry::Bvh>& bvh)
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

	if (active_.nodes && bvh == uploaded_bvh_)
	{
		return true;
	}

	// Keep both SRVs valid even when the scene contains no supported occluders.
	const geometry::Bvh::Node empty_node = { {}, 0, {}, 0 };
	const geometry::Bvh::TraceTriangle empty_triangle = {};
	const auto nodes = bvh && !bvh->getNodes().empty() ? bvh->getNodes() : std::span(&empty_node, 1);
	const auto triangles = bvh && !bvh->getTriangles().empty() ? bvh->getTriangles() : std::span(&empty_triangle, 1);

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
	uploaded_bvh_ = bvh;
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
