#include "pointrsmvisibility.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"

#include <engine/core/utility/log.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/scene.h>

#include <algorithm>
#include <cstring>
#include <set>
#include <unordered_set>


namespace render {

namespace {

constexpr uint32_t kRefitGroupSize = 64;
constexpr uint32_t kMaxDispatchItems = 65535 * kRefitGroupSize;

struct RefitConstants
{
	uint32_t byte_offset;
	uint32_t count;
	uint32_t mode;
	uint32_t padding = 0;
};


template <typename T>
std::span<const T> getRecords(const std::vector<T>& records)
{
	// An empty hierarchy still needs valid descriptors in both Gather variants.
	static const T empty{};
	return records.empty() ? std::span(&empty, 1) : std::span<const T>(records);
}


template <typename T>
IBuffer* createStructuredBuffer(GpuResourceManager& resources, std::span<const T> records, bool writable)
{
	IBuffer::Desc desc = {};
	desc.size = records.size_bytes();
	desc.stride = sizeof(T);
	desc.usage = writable ? EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess : EBufferUsage::kStructured;
	return resources.createBuffer(desc);
}

}  // namespace


PointRsmVisibility::PointRsmVisibility(IRenderDevice& render_device, IPipelineState& refit_pipeline)
	: render_device_(render_device)
	, refit_pipeline_(refit_pipeline)
{}


const IBuffer& PointRsmVisibility::getNodes() const
{
	return *active_.tlas;
}


const IBuffer& PointRsmVisibility::getTriangles() const
{
	return *active_.triangles;
}


const IBuffer& PointRsmVisibility::getBlasNodes() const
{
	return *active_.blas;
}


const IBuffer& PointRsmVisibility::getInstances() const
{
	return *active_.instances;
}


bool PointRsmVisibility::update(const scene::Scene* scene)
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

	if (!scene)
	{
		if (active_.tlas && !visibility_enabled_)
		{
			return true;
		}
		if (!uploadGeometry({}, {}, true))
		{
			return false;
		}
		changes_.reset();
		geometry_ = {};
		mesh_cache_ = {};
		uploaded_blas_count_ = 0;
		visibility_enabled_ = false;
		world_fallback_ = false;
		++revision_;
		return true;
	}

	scene->prepareStaticMeshResources();
	const std::shared_ptr<const scene::StaticMeshChanges> changes = scene->getStaticMeshChanges();
	const uint64_t geometry_revision = scene->getResourceManager().getGeometryRevision();
	const bool same_scene = visibility_enabled_ && changes_.lock() == changes;
	if (same_scene && scene_revision_ == changes->revision && geometry_revision_ == geometry_revision)
	{
		return true;
	}

	const auto& journal = changes->transforms;
	const bool can_refit = same_scene && !world_fallback_ && geometry_revision_ == geometry_revision &&
		scene_revision_ >= changes->layout_revision && !journal.empty() && scene_revision_ >= journal.front().revision - 1;
	if (can_refit)
	{
		std::vector<RsmBvhTransformUpdate> updates;
		std::set<std::weak_ptr<const scene::StaticMeshActor>, std::owner_less<>> visited;
		bool needs_layout = false;
		for (auto event = journal.rbegin(); event != journal.rend() && event->revision > scene_revision_ && !needs_layout; ++event)
		{
			const auto found = geometry_.actor_instances.find(event->actor);
			if (found == geometry_.actor_instances.end() || !visited.insert(event->actor).second)
			{
				continue;
			}
			const auto actor = event->actor.lock();
			if (!actor)
			{
				needs_layout = true;
				break;
			}
			for (uint32_t index : found->second)
			{
				const auto update = geometry_.makeTransformUpdate(index, *actor);
				if (!update)
				{
					needs_layout = true;
					break;
				}
				if (update->world != geometry_.instance_sources[index].world)
				{
					updates.push_back(*update);
				}
			}
		}

		if (!needs_layout)
		{
			if (!updates.empty())
			{
				if (!refit(updates))
				{
					return false;
				}
				for (const RsmBvhTransformUpdate& update : updates)
				{
					geometry_.instance_sources[update.instance_index].world = update.world;
				}
				++revision_;
			}
			scene_revision_ = changes->revision;
			return true;
		}
	}

	// Mesh pointers are valid within the scene's resource manager lifetime. A new scene gets a fresh cache.
	RsmVisibilityMeshCache replacement_cache;
	RsmVisibilityMeshCache& cache = same_scene ? mesh_cache_ : replacement_cache;
	auto new_geometry = RsmVisibilityGeometry::build(*scene, cache);
	const bool use_world_fallback = !new_geometry;
	if (use_world_fallback)
	{
		// Singular instance transforms can leave valid world-space triangles, but cannot transform a ray to mesh space.
		const auto flat_bvh = scene->getStaticMeshBvh();
		if (!flat_bvh)
		{
			return false;
		}
		RsmVisibilityMeshCache fallback_cache;
		new_geometry = RsmVisibilityGeometry::buildWorldFallback(*flat_bvh, fallback_cache);
		if (!new_geometry || !uploadGeometry(*new_geometry, fallback_cache, true))
		{
			return false;
		}
	}
	else
	{
		const bool replace_blas = !same_scene || world_fallback_ || cache.blas_nodes.size() != uploaded_blas_count_;
		if (!uploadGeometry(*new_geometry, cache, replace_blas))
		{
			return false;
		}
	}

	if (!same_scene)
	{
		mesh_cache_ = std::move(replacement_cache);
	}
	geometry_ = std::move(*new_geometry);
	changes_ = changes;
	scene_revision_ = changes->revision;
	geometry_revision_ = geometry_revision;
	uploaded_blas_count_ = mesh_cache_.blas_nodes.size();
	visibility_enabled_ = true;
	world_fallback_ = use_world_fallback;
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


bool PointRsmVisibility::uploadGeometry(const RsmVisibilityGeometry& geometry, const RsmVisibilityMeshCache& cache, bool replace_blas)
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	const auto tlas = getRecords(geometry.tlas_nodes);
	const auto instances = getRecords(geometry.instances);
	const auto blas = getRecords(cache.blas_nodes);
	const auto triangles = getRecords(cache.triangles);

	Buffers replacement;
	replacement.tlas = createStructuredBuffer(resources, tlas, true);
	replacement.instances = createStructuredBuffer(resources, instances, true);
	if (replace_blas)
	{
		replacement.blas = createStructuredBuffer(resources, blas, false);
		replacement.triangles = createStructuredBuffer(resources, triangles, false);
	}
	if (!replacement.tlas || !replacement.instances || (replace_blas && (!replacement.blas || !replacement.triangles)))
	{
		releaseBuffers(replacement);
		LOG_ERROR("Point light RSM", "Failed to allocate the two-level visibility BVH.");
		return false;
	}

	SET_RENDER_OBJECT_DEBUG_NAME(*replacement.tlas, "PointRsmTlas");
	SET_RENDER_OBJECT_DEBUG_NAME(*replacement.instances, "PointRsmBvhInstances");
	if (replace_blas)
	{
		SET_RENDER_OBJECT_DEBUG_NAME(*replacement.blas, "PointRsmBlasNodes");
		SET_RENDER_OBJECT_DEBUG_NAME(*replacement.triangles, "PointRsmBlasTriangles");
	}

	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Upload point RSM BVH");
	const bool uploaded = commands.uploadBuffer(*replacement.tlas, tlas.data(), tlas.size_bytes()) &&
		commands.uploadBuffer(*replacement.instances, instances.data(), instances.size_bytes()) &&
		(!replace_blas || (commands.uploadBuffer(*replacement.blas, blas.data(), blas.size_bytes()) &&
			commands.uploadBuffer(*replacement.triangles, triangles.data(), triangles.size_bytes())));
	render_device_.submitCommandList(commands);
	if (!uploaded)
	{
		// uploadBuffer retains native destinations for any copies already recorded.
		releaseBuffers(replacement);
		LOG_ERROR("Point light RSM", "Failed to upload the two-level visibility BVH.");
		return false;
	}

	if (!replace_blas)
	{
		replacement.triangles = active_.triangles;
		replacement.blas = active_.blas;
		replacement.last_use = active_.last_use;
		active_.triangles = nullptr;
		active_.blas = nullptr;
	}
	if (active_.last_use != 0 && !render_device_.isDirectQueueComplete(active_.last_use))
	{
		retired_.push_back(active_);
	}
	else
	{
		releaseBuffers(active_);
	}
	active_ = replacement;
	return true;
}


bool PointRsmVisibility::refit(std::span<const RsmBvhTransformUpdate> updates)
{
	std::vector<std::vector<uint32_t>> levels;
	std::unordered_set<uint32_t> dirty_nodes;
	for (const RsmBvhTransformUpdate& update : updates)
	{
		for (uint32_t node = geometry_.node_parents[update.leaf_index]; node != UINT32_MAX; node = geometry_.node_parents[node])
		{
			if (!dirty_nodes.insert(node).second)
			{
				break;
			}
			const uint32_t level = geometry_.node_depths[node];
			if (level >= levels.size())
			{
				levels.resize(static_cast<size_t>(level) + 1);
			}
			levels[level].push_back(node);
		}
	}

	const size_t byte_count = updates.size_bytes() + dirty_nodes.size() * sizeof(uint32_t);
	if (byte_count > UINT32_MAX)
	{
		return false;
	}
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Refit point RSM BVH");
	const UploadAllocation upload = commands.allocateUpload(byte_count);
	if (!upload.isValid() || upload.offset > UINT32_MAX - byte_count)
	{
		render_device_.submitCommandList(commands);
		return false;
	}

	std::memcpy(upload.data, updates.data(), updates.size_bytes());
	size_t cpu_offset = updates.size_bytes();
	for (auto level = levels.rbegin(); level != levels.rend(); ++level)
	{
		if (!level->empty())
		{
			const size_t level_bytes = level->size() * sizeof(uint32_t);
			std::memcpy(upload.data + cpu_offset, level->data(), level_bytes);
			cpu_offset += level_bytes;
		}
	}

	commands.setPipelineState(refit_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(upload.buffer), DescriptorResource::bufferUAV(active_.tlas),
		DescriptorResource::bufferUAV(active_.instances) });
	if (commands.hasDescriptorBindingFailure())
	{
		render_device_.submitCommandList(commands);
		return false;
	}
	// The preceding frame submitted the visibility reads on this same direct queue.
	commands.transitionBuffer(*active_.tlas, EResourceState::kCommon, EResourceState::kUnorderedAccess);
	commands.transitionBuffer(*active_.instances, EResourceState::kCommon, EResourceState::kUnorderedAccess);
	uint32_t offset = static_cast<uint32_t>(upload.offset);
	const auto dispatch = [&](size_t count, uint32_t stride, uint32_t mode)
	{
		while (count != 0)
		{
			const uint32_t items = static_cast<uint32_t>(std::min(count, size_t{ kMaxDispatchItems }));
			const RefitConstants constants{ offset, items, mode };
			commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
			commands.dispatch((items + kRefitGroupSize - 1) / kRefitGroupSize, 1, 1);
			offset += items * stride;
			count -= items;
		}
	};
	{
		PROFILE_GPU(commands, "RSM TLAS refit");
		dispatch(updates.size(), sizeof(RsmBvhTransformUpdate), 0);
		for (auto level = levels.rbegin(); level != levels.rend(); ++level)
		{
			if (!level->empty())
			{
				commands.bufferUavBarrier(*active_.tlas);
				dispatch(level->size(), sizeof(uint32_t), 1);
			}
		}
	}
	commands.transitionBuffer(*active_.instances, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
	commands.transitionBuffer(*active_.tlas, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
	return true;
}


void PointRsmVisibility::releaseBuffers(const Buffers& buffers)
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	for (IBuffer* buffer : { buffers.tlas, buffers.triangles, buffers.blas, buffers.instances })
	{
		if (buffer)
		{
			resources.releaseBuffer(*buffer);
		}
	}
}

}  // namespace render
