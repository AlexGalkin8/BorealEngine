#include "radeonraystlas.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"
#include "radeonraysstats.hpp"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/log.h>
#include <engine/math/matrix.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/interface/raytracing.h>

#include <algorithm>
#include <cstring>
#include <vector>


namespace render {

namespace {

// Radeon Rays 4.1 DX12 TLAS result layout: BVH2 nodes, followed by aligned inverse/forward transforms.
constexpr size_t kRadeonNodeStride = RadeonRaysBLAS::kNodeStride;
constexpr size_t kRadeonTransformStride = 48;
constexpr size_t kRadeonSceneAlignment = RadeonRaysBLAS::kAlignment;
constexpr uint32_t kAlternateRootsPerBlas = 16;
constexpr uint32_t kAlternateEntryStride = 32;

size_t getSceneTransformOffset(uint32_t instance_count)
{
	const size_t nodes_size = (size_t{ instance_count } * 2 - 1) * kRadeonNodeStride;
	return (nodes_size + kRadeonSceneAlignment - 1) & ~(kRadeonSceneAlignment - 1);
}

static_assert(sizeof(RayTracingInstanceHitRemap) == 4 * sizeof(uint32_t));

constexpr uint32_t kSurfaceTransformWords = kRadeonTransformStride / sizeof(uint32_t);
constexpr uint32_t kSurfaceRangeWords = 5;

bool validateSurfaceUpdates(const RayTracingSurfaceUpdates& surfaces, std::span<const RayTracingInstanceHitRemap> remap)
{
	for (const RayTracingSurfaceUpdate& draw : surfaces.draws)
	{
		if (draw.instance >= remap.size() || !draw.vertex_buffer || draw.vertex_stride < 3 * sizeof(float) ||
			draw.vertex_stride % sizeof(float) != 0 || draw.vertex_buffer->getDesc().size > UINT32_MAX)
		{
			return false;
		}
		const auto& range = remap[draw.instance];
		const size_t end = size_t{ range.first_triangle } + range.triangle_count;
		if (!range.triangle_count || end > surfaces.triangles.getDesc().size / (4 * sizeof(uint32_t)) ||
			end > surfaces.vertices.getDesc().size / (9 * sizeof(float)))
		{
			return false;
		}
	}
	return true;
}

}  // namespace


uint32_t RadeonRaysTLAS::Scene::getPrimitiveRemapCount() const
{
	return primitive_remap ? static_cast<uint32_t>(primitive_remap->getDesc().size / sizeof(uint32_t)) : 0;
}


#ifndef BOREAL_DEPLOY
RadeonRaysTLAS::RadeonRaysTLAS(D3D12RenderDevice& device, RadeonRaysContext& sdk, RadeonRaysResources& buffers, RadeonRaysBLAS& blas,
	RadeonRaysStats& counters)
	: device_(device)
	, sdk_(sdk)
	, buffers_(buffers)
	, blas_(blas)
	, counters_(counters)
{
}


void RadeonRaysTLAS::fillStats(IBuffer& geometry, BvhStats& stats) const
{
	const auto* scene = find(geometry);
	if (scene && scene->ready && scene->hierarchy)
	{
		const auto& hierarchy = *scene->hierarchy;
		hierarchy.blas.fillStats(stats);
		stats.alternate_tlas_memory = hierarchy.memory;
		stats.alternate_roots = hierarchy.alternate_entry_count;
		stats.alternate_tlas_nodes = hierarchy.alternate_node_count;
	}
}
#else
RadeonRaysTLAS::RadeonRaysTLAS(D3D12RenderDevice& device, RadeonRaysContext& sdk, RadeonRaysResources& buffers, RadeonRaysBLAS& blas)
	: device_(device)
	, sdk_(sdk)
	, buffers_(buffers)
	, blas_(blas)
{
}
#endif


const RadeonRaysTLAS::Scene* RadeonRaysTLAS::find(IBuffer& geometry) const
{
	const auto entry = scenes_.find(&geometry);
	return entry != scenes_.end() ? &entry->second : nullptr;
}


bool RadeonRaysTLAS::prepareTransformPipelines()
{
	if (!surface_update_pipeline_)
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "raytracing/bvh/radeon_surface_update";
		desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, kSurfaceTransformWords + kSurfaceRangeWords);
		desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
		desc.resource_layout_state[2] = RootParameter::makeSRVDescriptor(1);
		desc.resource_layout_state[3] = RootParameter::makeUAVDescriptor(0);
		desc.resource_layout_state[4] = RootParameter::makeUAVDescriptor(1);
		surface_update_pipeline_ = device_.getPipelineStateManager().createPipelineState(desc);
	}
	if (!shared_wide_refit_pipeline_)
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "raytracing/bvh/radeon_alternate_roots";
		desc.shader_state.addDefine(L"SHARED_WIDE_REFIT", L"1");
		desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 5);
		desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
		desc.resource_layout_state[2] = RootParameter::makeUAVDescriptor(0);
		desc.resource_layout_state[3] = RootParameter::makeSRVDescriptor(3);
		shared_wide_refit_pipeline_ = device_.getPipelineStateManager().createPipelineState(desc);
	}
	return surface_update_pipeline_ && shared_wide_refit_pipeline_;
}


void RadeonRaysTLAS::updateSurfaces(D3D12CommandList& commands, const RayTracingSurfaceUpdates& surfaces, std::span<const SharedBlasInstance> roots,
	std::span<const RayTracingInstanceHitRemap> remap)
{
	PROFILE_GPU(commands, "Update moved ray tracing surfaces");
	using State = EResourceState;
	commands.transitionBuffer(surfaces.triangles, State::kCommon, State::kShaderResource);
	commands.transitionBuffer(surfaces.vertices, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(surfaces.materials, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(*surface_update_pipeline_);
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
		commands.setComputeRoot32BitConstants(0, kSurfaceTransformWords, roots[draw.instance].world);
		for (uint32_t offset = 0; offset < range.triangle_count;)
		{
			const uint32_t count = std::min(kMaxTriangles, range.triangle_count - offset);
			const uint32_t constants[] = { range.first_triangle, range.triangle_count, draw.vertex_stride, draw.surface_offset, offset };
			commands.setComputeRoot32BitConstants(0, kSurfaceRangeWords, constants, kSurfaceTransformWords);
			commands.dispatch((count + kGroupSize - 1) / kGroupSize, 1, 1);
			offset += count;
		}
	}
	commands.transitionBuffer(surfaces.triangles, State::kShaderResource, State::kCommon);
	commands.transitionBuffer(surfaces.vertices, State::kUnorderedAccess, State::kCommon);
	commands.transitionBuffer(surfaces.materials, State::kUnorderedAccess, State::kCommon);
}


bool RadeonRaysTLAS::buildAlternateRoots(D3D12CommandList& commands, SharedHierarchy& hierarchy, uint32_t first_world_instance,
	D3D12_GPU_VIRTUAL_ADDRESS roots_address)
{
	auto*& pipeline = shared_wide_root_pipeline_;
	if (!pipeline)
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "raytracing/bvh/radeon_alternate_roots";
		desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 5);
		desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
		for (uint32_t slot = 0; slot < 3; ++slot)
		{
			desc.resource_layout_state[slot + 2] = RootParameter::makeUAVDescriptor(slot);
		}
		desc.resource_layout_state[5] = RootParameter::makeSRVDescriptor(2);
		desc.resource_layout_state[6] = RootParameter::makeSRVDescriptor(3);
		pipeline = device_.getPipelineStateManager().createPipelineState(desc);
	}
	if (!pipeline)
	{
		LOG_WARNING("Radeon Rays", "Alternate root builder unavailable.");
		return false;
	}
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	IBuffer* entries = buffers_.allocateTemporary({ size_t{ hierarchy.max_entries } * kAlternateEntryStride,
		0, kAlternateEntryStride, usage }, "RadeonAlternateRootEntries");
	IBuffer* counts = buffers_.allocateTemporary({ 2 * sizeof(uint32_t), 0, sizeof(uint32_t), usage }, "RadeonAlternateRootCounts");
	if (!entries || !counts)
	{
		LOG_WARNING("Radeon Rays", "Alternate root build allocation failed.");
		return false;
	}
	using State = EResourceState;
	PROFILE_GPU(commands, "Build alternate-root TLAS");
	commands.transitionBuffer(*entries, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(*counts, State::kCommon, State::kUnorderedAccess);
	commands.setPipelineState(*pipeline);
	const uint32_t constants[] = { hierarchy.top_node_count, first_world_instance, hierarchy.roots_per_blas,
		hierarchy.max_entries, hierarchy.shared_node_bits };
	commands.setComputeRoot32BitConstants(0, 5, constants);
	auto* native = commands.getD3D12CommandList();
	native->SetComputeRootShaderResourceView(1, roots_address);
	native->SetComputeRootUnorderedAccessView(2, getBufferGpuAddress(*hierarchy.nodes));
	native->SetComputeRootUnorderedAccessView(3, getBufferGpuAddress(*entries));
	native->SetComputeRootUnorderedAccessView(4, getBufferGpuAddress(*counts));
	native->SetComputeRootShaderResourceView(5, getBufferGpuAddress(*hierarchy.blas.arena));
	native->SetComputeRootShaderResourceView(6, getBufferGpuAddress(*hierarchy.blas.geometries));
	commands.dispatch(1, 1, 1);
#ifndef BOREAL_DEPLOY
	// Only static clusters expand into multiple roots. Moving local instances preserves both counts.
	if (hierarchy.alternate_readback || hierarchy.alternate_entry_count != 0)
	{
		return true;
	}
	hierarchy.alternate_readback = buffers_.allocate({ 2 * sizeof(uint32_t), 0, 0, EBufferUsage::kCpuRead }, "RadeonAlternateRootReadback");
	if (hierarchy.alternate_readback)
	{
		commands.transitionBuffer(*counts, State::kUnorderedAccess, State::kCopySrc);
		commands.copyBufferToReadback(*counts, *hierarchy.alternate_readback, 2 * sizeof(uint32_t));
		commands.transitionBuffer(*counts, State::kCopySrc, State::kCommon);
	}
#endif
	return true;
}


void RadeonRaysTLAS::refitWideRoots(D3D12CommandList& commands, SharedHierarchy& hierarchy, uint32_t first_world_instance,
	D3D12_GPU_VIRTUAL_ADDRESS roots_address)
{
	PROFILE_GPU(commands, "Refit alternate-root TLAS");
	commands.setPipelineState(*shared_wide_refit_pipeline_);
	const uint32_t constants[] = { hierarchy.top_node_count, first_world_instance, hierarchy.roots_per_blas,
		hierarchy.max_entries, hierarchy.shared_node_bits };
	commands.setComputeRoot32BitConstants(0, 5, constants);
	auto* native = commands.getD3D12CommandList();
	native->SetComputeRootShaderResourceView(1, roots_address);
	native->SetComputeRootUnorderedAccessView(2, getBufferGpuAddress(*hierarchy.nodes));
	native->SetComputeRootShaderResourceView(3, getBufferGpuAddress(*hierarchy.blas.geometries));
	commands.dispatch(1, 1, 1);
}


bool RadeonRaysTLAS::allocateSharedHierarchy(SharedHierarchy& hierarchy, const RadeonRaysBLAS::Plan& plan, uint32_t first_world_instance)
{
	constexpr EBufferUsage kUsage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	hierarchy.shared_node_bits = plan.shared_node_bits;
	const uint32_t instance_count = static_cast<uint32_t>(plan.roots.size());
	const uint32_t world_count = instance_count - first_world_instance;
	hierarchy.roots_per_blas = world_count == 0 ? 1u :
		std::min(kAlternateRootsPerBlas, (RadeonRaysBLAS::kMaxEntries - first_world_instance) / world_count);
	hierarchy.max_entries = world_count * hierarchy.roots_per_blas + first_world_instance;
	hierarchy.transform_offset = getSceneTransformOffset(instance_count);
	hierarchy.top_node_count = instance_count * 2 - 1;
	const uint32_t top_capacity = std::max(1u, hierarchy.max_entries - 1);
	hierarchy.nodes = buffers_.allocate({ size_t{ top_capacity } * kRadeonNodeStride, 0,
		static_cast<uint32_t>(kRadeonNodeStride), kUsage }, "RadeonSharedAlternateTLAS");
	if (!hierarchy.nodes)
	{
		return false;
	}
#ifndef BOREAL_DEPLOY
	hierarchy.memory = counters_.getBufferMemory(*hierarchy.nodes);
#endif
	return true;
}


bool RadeonRaysTLAS::recordSharedScene(D3D12CommandList& commands, IBuffer& binary_arena, Scene& scene, RadeonRaysBLAS::Plan& plan)
{
	scene.hierarchy = std::make_unique<SharedHierarchy>();
	SharedHierarchy& result = *scene.hierarchy;
	if (!allocateSharedHierarchy(result, plan, scene.first_world_instance) ||
		!blas_.buildShared(commands, binary_arena, result.blas, plan))
	{
		return false;
	}
#ifndef BOREAL_DEPLOY
	result.memory += counters_.getBufferMemory(*result.blas.roots);
#endif
	using State = EResourceState;
	commands.transitionBuffer(*result.nodes, State::kCommon, State::kUnorderedAccess);
	const bool ready = buildAlternateRoots(commands, result, scene.first_world_instance, getBufferGpuAddress(*result.blas.roots));
	commands.transitionBuffer(*result.nodes, State::kUnorderedAccess, State::kCommon);
	commands.transitionBuffer(*result.blas.roots, State::kShaderResource, State::kCommon);
	commands.transitionBuffer(*result.blas.arena, State::kShaderResource, State::kCommon);
	commands.transitionBuffer(*result.blas.geometries, State::kShaderResource, State::kCommon);
	return ready;
}


bool RadeonRaysTLAS::prepareSceneRemap()
{
	if (!scene_remap_pipeline_)
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "raytracing/ray_scene_hits";
		desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
		desc.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
		desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(0, 3);
		desc.resource_layout_state[3] = RootParameter::makeSRVDescriptor(1);
		scene_remap_pipeline_ = device_.getPipelineStateManager().createPipelineState(desc);
	}
	return scene_remap_pipeline_ != nullptr;
}


void RadeonRaysTLAS::remapSceneHits(D3D12CommandList& commands, const Scene& scene, IBuffer& hits, uint32_t count, size_t offset)
{
	PROFILE_GPU(commands, "Remap TLAS hits");
	using State = EResourceState;
	commands.bufferUavBarrier(hits);
	commands.transitionBuffer(*scene.hit_remap, State::kCommon, State::kShaderResource);
	if (scene.primitive_remap)
	{
		commands.transitionBuffer(*scene.primitive_remap, State::kCommon, State::kShaderResource);
	}
	commands.setPipelineState(*scene_remap_pipeline_);
	auto* native = commands.getD3D12CommandList();
	native->SetComputeRootShaderResourceView(0, getBufferGpuAddress(*scene.hit_remap));
	native->SetComputeRootUnorderedAccessView(1, getBufferGpuAddress(hits) + offset);
	native->SetComputeRootShaderResourceView(3, getBufferGpuAddress(scene.primitive_remap ? *scene.primitive_remap : *scene.hit_remap));
	const uint32_t constants[] = { count, scene.instance_count, scene.getPrimitiveRemapCount() };
	commands.setComputeRoot32BitConstants(2, 3, constants);
	commands.dispatch((count + 63) / 64, 1, 1);
	commands.bufferUavBarrier(hits);
	commands.transitionBuffer(*scene.hit_remap, State::kShaderResource, State::kCommon);
	if (scene.primitive_remap)
	{
		commands.transitionBuffer(*scene.primitive_remap, State::kShaderResource, State::kCommon);
	}
}


bool RadeonRaysTLAS::buildScene(ICommandList& commands, std::span<const RayTracingInstance> instances, IBuffer& result,
	IBuffer& scratch, IBuffer& hit_remap, IBuffer* primitive_remap, uint32_t first_world_instance)
{
	const bool shared_blas = first_world_instance != UINT32_MAX;
	if (!sdk_.supportsInstancing() || instances.empty() || instances.size() > UINT32_MAX ||
		find(result))
	{
		return false;
	}
	if (hit_remap.getDesc().size < instances.size() * sizeof(RayTracingInstanceHitRemap) ||
		(primitive_remap && primitive_remap->getDesc().size / sizeof(uint32_t) > UINT32_MAX))
	{
		return false;
	}

	const uint32_t count = static_cast<uint32_t>(instances.size());
	RadeonRaysBLAS::Plan plan;
	if (shared_blas)
	{
		const size_t min_size = getSceneTransformOffset(count) + size_t{ count } * 2 * kRadeonTransformStride;
		if (result.getDesc().size < min_size || !RadeonRaysBLAS::planShared(instances, first_world_instance, plan))
		{
			LOG_WARNING("Radeon Rays", "Invalid shared BLAS layout or unsupported instance address range.");
			return false;
		}
		// Local instances can move on the first frame. Compile both update shaders during scene preparation.
		if (!blas_.prepareShared() || (first_world_instance != 0 && !prepareTransformPipelines()))
		{
			return false;
		}
	}
	if (!shared_blas && !prepareSceneRemap())
	{
		return false;
	}

	auto scene = sdk_.wrapBuffer(result);
	if (!scene)
	{
		return false;
	}
	// Keep even a partially recorded scene alive until releaseScene runs after its fence.
	auto& registered = scenes_.try_emplace(&result, std::move(scene), hit_remap, primitive_remap, count).first->second;
	auto& native_commands = static_cast<D3D12CommandList&>(commands);
	if (!sdk_.buildScene(commands, instances, registered.handle, scratch, shared_blas))
	{
		return false;
	}
	registered.first_world_instance = first_world_instance;
	registered.ready = !shared_blas || recordSharedScene(native_commands, *instances.front().geometry, registered, plan);
	return registered.ready;
}


bool RadeonRaysTLAS::updateWideScene(ICommandList& commands, IBuffer& scene, std::span<const RayTracingInstance> local_instances,
	std::span<const RayTracingInstanceHitRemap> remap, const RayTracingSurfaceUpdates* surfaces)
{
	auto& native = static_cast<D3D12CommandList&>(commands);
	const auto entry = scenes_.find(&scene);
	if (native.getType() != ECommandListType::kDirect ||
		entry == scenes_.end() || !entry->second.ready || !entry->second.hierarchy ||
		local_instances.empty() || local_instances.size() != entry->second.first_world_instance || remap.size() != local_instances.size())
	{
		return false;
	}
	const bool update_surfaces = surfaces && !surfaces->draws.empty();
	if (update_surfaces && !validateSurfaceUpdates(*surfaces, remap))
	{
		return false;
	}
	Scene& registered = entry->second;
	SharedHierarchy& hierarchy = *registered.hierarchy;
	std::vector<SharedBlasInstance> roots = hierarchy.blas.instances;
	const size_t roots_bytes = roots.size() * sizeof(SharedBlasInstance);
	const size_t transform_bytes = local_instances.size() * 2 * kRadeonTransformStride;
	const UploadAllocation upload = commands.allocateUpload(roots_bytes + transform_bytes + remap.size_bytes(), kRadeonSceneAlignment);
	if (!upload.isValid())
	{
		return false;
	}
	for (size_t i = 0; i < local_instances.size(); ++i)
	{
		const math::Matrix4x4& world = local_instances[i].world;
		const std::optional<math::Matrix4x4> inverse = math::invertAffineTransform(world);
		if (!inverse || remap[i].triangle_count != roots[i].triangle_count)
		{
			return false;
		}
		// The SDK traversal layout stores an inverse/forward 3x4 matrix pair per instance.
		float transforms[2][3][4];
		for (uint32_t row = 0; row < 3; ++row)
		{
			for (uint32_t column = 0; column < 4; ++column)
			{
				transforms[0][row][column] = inverse->at(row, column);
				transforms[1][row][column] = world.at(row, column);
			}
		}
		std::memcpy(roots[i].world, transforms[1], kRadeonTransformStride);
		std::memcpy(upload.data + roots_bytes + i * sizeof(transforms), transforms, sizeof(transforms));
	}
	std::memcpy(upload.data, roots.data(), roots_bytes);
	std::memcpy(upload.data + roots_bytes + transform_bytes, remap.data(), remap.size_bytes());

	// Refit from staged instance headers. Only commit the new transforms and hit mapping after all allocations succeed.
	using State = EResourceState;
	commands.transitionBuffer(*hierarchy.nodes, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(*hierarchy.blas.geometries, State::kCommon, State::kShaderResource);
	refitWideRoots(native, hierarchy, registered.first_world_instance, getBufferGpuAddress(*upload.buffer) + upload.offset);
	commands.transitionBuffer(*hierarchy.nodes, State::kUnorderedAccess, State::kCommon);
	commands.transitionBuffer(*hierarchy.blas.geometries, State::kShaderResource, State::kCommon);

	const auto copy = [&](IBuffer& buffer, size_t destination, size_t offset, size_t size)
	{
		commands.transitionBuffer(buffer, State::kCommon, State::kCopyDest);
		native.getD3D12CommandList()->CopyBufferRegion(static_cast<D3D12Buffer&>(buffer).getResource(), destination,
			static_cast<const D3D12Buffer&>(*upload.buffer).getResource(), upload.offset + offset, size);
		commands.transitionBuffer(buffer, State::kCopyDest, State::kCommon);
	};
	copy(*hierarchy.blas.roots, 0, 0, roots_bytes);
	copy(scene, hierarchy.transform_offset, roots_bytes, transform_bytes);
	copy(*registered.hit_remap, 0, roots_bytes + transform_bytes, remap.size_bytes());
	if (update_surfaces)
	{
		updateSurfaces(native, *surfaces, roots, remap);
	}
	hierarchy.blas.instances = std::move(roots);
	return true;
}


void RadeonRaysTLAS::releaseScene(IBuffer& result)
{
	scenes_.erase(&result);
}


void RadeonRaysTLAS::recordSubmission(uint64_t fence)
{
	for (auto& entry : scenes_)
	{
		auto& hierarchy = entry.second.hierarchy;
		if (!entry.second.ready || !hierarchy)
		{
			continue;
		}
		blas_.recordSubmission(hierarchy->blas, fence);
#ifndef BOREAL_DEPLOY
		if (!hierarchy->alternate_readback)
		{
			continue;
		}
		if (hierarchy->alternate_fence == 0)
		{
			hierarchy->alternate_fence = fence;
		}
		if (hierarchy->alternate_fence != 0 && device_.isDirectQueueComplete(hierarchy->alternate_fence))
		{
			uint32_t counts[2]{};
			if (hierarchy->alternate_readback->read(counts, sizeof(counts)))
			{
				hierarchy->alternate_entry_count = counts[0];
				hierarchy->alternate_node_count = counts[1];
				hierarchy->alternate_readback.reset();
			}
		}
#endif
	}
}


}  // namespace render
