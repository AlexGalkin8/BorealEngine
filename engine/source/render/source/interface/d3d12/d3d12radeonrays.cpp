#include "d3d12radeonrays.hpp"

#include "affinetransform.hpp"
#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"
#include "d3d12widebvh.hpp"
#include "radeonraysblas.hpp"
#include "radeonrayscompaction.hpp"
#include "radeonrayscontext.hpp"
#include "radeonraysresources.hpp"
#include "radeonrayssorting.hpp"
#include "radeonraysstats.hpp"
#include "interface/gpuresourcemanager.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/log.h>
#include <engine/math/aabb.h>
#include <engine/render/debug/gpuprofiler.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>
#include <vector>


namespace render {

namespace {

// Radeon Rays 4.1 DX12 TLAS result layout: BVH2 nodes, followed by aligned inverse/forward transforms.
constexpr size_t kRadeonNodeStride = RadeonRaysBLAS::kNodeStride;
constexpr size_t kRadeonTransformStride = 48;
constexpr size_t kRadeonSceneAlignment = RadeonRaysBLAS::kAlignment;
constexpr uint32_t kRadeonSceneTraceGroupSize = 128;
constexpr uint32_t kAlternateRootsPerBlas = 16;
constexpr uint32_t kAlternateEntryStride = 32;

size_t getSceneTransformOffset(uint32_t instance_count)
{
	const size_t nodes_size = (size_t{ instance_count } * 2 - 1) * kRadeonNodeStride;
	return (nodes_size + kRadeonSceneAlignment - 1) & ~(kRadeonSceneAlignment - 1);
}

static_assert(sizeof(RadeonRaysInstanceHitRemap) == 4 * sizeof(uint32_t));

bool isPrimaryRayStage(ERayTraceStage stage)
{
	return stage == ERayTraceStage::kDiffusePrimary || stage == ERayTraceStage::kGiPrimary || stage == ERayTraceStage::kSpecularPrimary;
}

}  // namespace

struct D3D12RadeonRays::Impl
{
	struct SharedHierarchy
	{
		explicit SharedHierarchy(GpuResourceManager& manager) : resources(manager) {}
		SharedHierarchy(const SharedHierarchy&) = delete;
		SharedHierarchy& operator=(const SharedHierarchy&) = delete;

		GpuResourceManager& resources;
		IBuffer* nodes = nullptr;
		RadeonRaysBLAS::Shared blas;
		uint32_t top_node_count = 0;
		uint32_t max_entries = 0;
		uint32_t roots_per_blas = 0;
		uint32_t shared_node_bits = 0;
#ifndef BOREAL_DEPLOY
		BvhMemoryStats memory;
		IBuffer* alternate_readback = nullptr;
		uint64_t alternate_fence = 0;
		uint32_t alternate_entry_count = 0;
		uint32_t alternate_node_count = 0;
#endif

		~SharedHierarchy()
		{
			if (nodes)
			{
				resources.releaseBuffer(*nodes);
			}
#ifndef BOREAL_DEPLOY
			if (alternate_readback)
			{
				resources.releaseBuffer(*alternate_readback);
			}
#endif
		}
	};

	struct RegisteredScene
	{
		RegisteredScene(RadeonRaysContext::Buffer scene, IBuffer& remap, IBuffer* primitives, uint32_t count)
			: handle(std::move(scene))
			, hit_remap(&remap)
			, primitive_remap(primitives)
			, instance_count(count)
		{
		}

		RegisteredScene(const RegisteredScene&) = delete;
		RegisteredScene& operator=(const RegisteredScene&) = delete;

		RadeonRaysContext::Buffer handle;
		IBuffer* hit_remap;
		IBuffer* primitive_remap;
		uint32_t instance_count;
		uint32_t first_world_instance = UINT32_MAX;
		std::unique_ptr<SharedHierarchy> hierarchy;
		bool shared_blas = false;
		bool ready = false;
	};

	static constexpr uint32_t kSurfaceTransformWords = kRadeonTransformStride / sizeof(uint32_t);
	static constexpr uint32_t kSurfaceRangeWords = 5;

	static bool validateSurfaceUpdates(const RadeonRaysSurfaceUpdates& surfaces, std::span<const RadeonRaysInstanceHitRemap> remap)
	{
		for (const RadeonRaysSurfaceUpdate& draw : surfaces.draws)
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

	bool prepareTransformPipelines()
	{
		if (!surface_update_pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_surface_update";
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, kSurfaceTransformWords + kSurfaceRangeWords);
			desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
			desc.resource_layout_state[2] = RootParameter::makeSRVDescriptor(1);
			desc.resource_layout_state[3] = RootParameter::makeUAVDescriptor(0);
			desc.resource_layout_state[4] = RootParameter::makeUAVDescriptor(1);
			surface_update_pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		if (!shared_wide_refit_pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_alternate_roots";
			desc.shader_state.addDefine(L"SHARED_WIDE_REFIT", L"1");
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 5);
			desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
			desc.resource_layout_state[2] = RootParameter::makeUAVDescriptor(0);
			desc.resource_layout_state[3] = RootParameter::makeSRVDescriptor(3);
			shared_wide_refit_pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		return surface_update_pipeline && shared_wide_refit_pipeline;
	}

	void updateSurfaces(D3D12CommandList& commands, const RadeonRaysSurfaceUpdates& surfaces, std::span<const SharedBlasInstance> roots,
		std::span<const RadeonRaysInstanceHitRemap> remap)
	{
		PROFILE_GPU(commands, "Update moved ray tracing surfaces");
		using State = EResourceState;
		commands.transitionBuffer(surfaces.triangles, State::kCommon, State::kShaderResource);
		commands.transitionBuffer(surfaces.vertices, State::kCommon, State::kUnorderedAccess);
		commands.transitionBuffer(surfaces.materials, State::kCommon, State::kUnorderedAccess);
		commands.setPipelineState(*surface_update_pipeline);
		auto* native = commands.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(2, getBufferGpuAddress(surfaces.triangles));
		native->SetComputeRootUnorderedAccessView(3, getBufferGpuAddress(surfaces.vertices));
		native->SetComputeRootUnorderedAccessView(4, getBufferGpuAddress(surfaces.materials));

		// Draws write disjoint triangle and material ranges. Mesh vertex buffers promote to read-only use.
		constexpr uint32_t kGroupSize = 64;
		constexpr uint32_t kMaxTriangles = kGroupSize * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
		for (const RadeonRaysSurfaceUpdate& draw : surfaces.draws)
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

	bool buildAlternateRoots(D3D12CommandList& commands, SharedHierarchy& hierarchy, uint32_t first_world_instance,
		D3D12_GPU_VIRTUAL_ADDRESS roots_address)
	{
		auto*& pipeline = shared_wide_root_pipeline;
		if (!pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_alternate_roots";
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 5);
			desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
			for (uint32_t slot = 0; slot < 3; ++slot)
			{
				desc.resource_layout_state[slot + 2] = RootParameter::makeUAVDescriptor(slot);
			}
			desc.resource_layout_state[5] = RootParameter::makeSRVDescriptor(2);
			desc.resource_layout_state[6] = RootParameter::makeSRVDescriptor(3);
			pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		if (!pipeline)
		{
			LOG_WARNING("Radeon Rays", "Alternate root builder unavailable.");
			return false;
		}
		constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		IBuffer* entries = buffers.allocateTemporary({ size_t{ hierarchy.max_entries } * kAlternateEntryStride,
			0, kAlternateEntryStride, usage }, "RadeonAlternateRootEntries");
		IBuffer* counts = buffers.allocateTemporary({ 2 * sizeof(uint32_t), 0, sizeof(uint32_t), usage }, "RadeonAlternateRootCounts");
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
		hierarchy.alternate_readback = device.getResourceManager().createBuffer({ 2 * sizeof(uint32_t), 0, 0, EBufferUsage::kCpuRead });
		if (hierarchy.alternate_readback)
		{
			commands.transitionBuffer(*counts, State::kUnorderedAccess, State::kCopySrc);
			commands.copyBufferToReadback(*counts, *hierarchy.alternate_readback, 2 * sizeof(uint32_t));
			commands.transitionBuffer(*counts, State::kCopySrc, State::kCommon);
		}
#endif
		return true;
	}

	void refitWideRoots(D3D12CommandList& commands, SharedHierarchy& hierarchy, uint32_t first_world_instance,
		D3D12_GPU_VIRTUAL_ADDRESS roots_address)
	{
		PROFILE_GPU(commands, "Refit alternate-root TLAS");
		commands.setPipelineState(*shared_wide_refit_pipeline);
		const uint32_t constants[] = { hierarchy.top_node_count, first_world_instance, hierarchy.roots_per_blas,
			hierarchy.max_entries, hierarchy.shared_node_bits };
		commands.setComputeRoot32BitConstants(0, 5, constants);
		auto* native = commands.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(1, roots_address);
		native->SetComputeRootUnorderedAccessView(2, getBufferGpuAddress(*hierarchy.nodes));
		native->SetComputeRootShaderResourceView(3, getBufferGpuAddress(*hierarchy.blas.geometries));
		commands.dispatch(1, 1, 1);
	}

	bool allocateSharedHierarchy(SharedHierarchy& hierarchy, const RadeonRaysBLAS::Plan& plan, uint32_t first_world_instance)
	{
		GpuResourceManager& resources = hierarchy.resources;
		constexpr EBufferUsage kUsage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		hierarchy.shared_node_bits = plan.shared_node_bits;
		const uint32_t instance_count = static_cast<uint32_t>(plan.roots.size());
		const uint32_t world_count = instance_count - first_world_instance;
		hierarchy.roots_per_blas = world_count == 0 ? 1u :
			std::min(kAlternateRootsPerBlas, (RadeonRaysBLAS::kMaxEntries - first_world_instance) / world_count);
		hierarchy.max_entries = world_count * hierarchy.roots_per_blas + first_world_instance;
		hierarchy.top_node_count = instance_count * 2 - 1;
		const uint32_t top_capacity = std::max(1u, hierarchy.max_entries - 1);
		hierarchy.nodes = resources.createBuffer({ size_t{ top_capacity } * kRadeonNodeStride, 0,
			static_cast<uint32_t>(kRadeonNodeStride), kUsage });
		if (!hierarchy.nodes)
		{
			return false;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*hierarchy.nodes, "RadeonSharedAlternateTLAS");
#ifndef BOREAL_DEPLOY
		hierarchy.memory = counters.getBufferMemory(*hierarchy.nodes);
#endif
		return true;
	}

	bool recordSharedScene(D3D12CommandList& commands, IBuffer& binary_arena, RegisteredScene& scene, RadeonRaysBLAS::Plan& plan)
	{
		scene.hierarchy = std::make_unique<SharedHierarchy>(device.getResourceManager());
		SharedHierarchy& result = *scene.hierarchy;
		if (!allocateSharedHierarchy(result, plan, scene.first_world_instance) ||
			!blas.buildShared(commands, binary_arena, result.blas, plan))
		{
			return false;
		}
#ifndef BOREAL_DEPLOY
		result.memory += counters.getBufferMemory(*result.blas.roots);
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


	bool prepareSharedTracePipelines(bool world_only)
	{
		for (const bool closest : { false, true })
		{
			for (const bool indirect : { false, true })
			{
				IPipelineState* pipeline = prepareSharedWideTrace(closest, indirect, world_only, false);
				if (!pipeline)
				{
					return false;
				}
			}
		}
		// Local instances can move on the first frame. Compile both update shaders during scene preparation.
		return world_only || prepareTransformPipelines();
	}

	IPipelineState* prepareSharedWideTrace(bool closest_hit, bool indirect, bool world_only, bool sample_traversal)
	{
		const size_t index = (closest_hit ? 0u : 1u) | (indirect ? 2u : 0u) | (world_only ? 4u : 0u) |
			(sample_traversal ? 8u : 0u);
		auto*& pipeline = shared_wide_trace_pipelines[index];
		if (!pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/radeon_shared_wide_trace";
			if (!closest_hit)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_ANY", L"1");
			}
			if (indirect)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_INDIRECT", L"1");
			}
			if (world_only)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_WORLD_SPACE_ONLY", L"1");
			}
			desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 4);
			for (uint32_t slot = 0; slot < 4; ++slot)
			{
				desc.resource_layout_state[slot + 1] = RootParameter::makeSRVDescriptor(slot);
			}
			for (uint32_t slot = 0; slot < 5; ++slot)
			{
				desc.resource_layout_state[slot + 5] = RootParameter::makeUAVDescriptor(slot);
			}
			if (sample_traversal)
			{
				desc.shader_state.addDefine(L"RAY_TRACE_SAMPLE_TRAVERSAL", L"1");
				desc.resource_layout_state[10] = RootParameter::makeUAVDescriptor(5);
			}
			pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		return pipeline;
	}

	void dispatchSharedWideTrace(D3D12CommandList& commands, IPipelineState& pipeline, const RegisteredScene& scene, IBuffer& geometry,
		IBuffer& rays, IBuffer& hits, IBuffer& scratch, IBuffer* active_count, uint32_t count, size_t ray_offset, size_t hit_offset,
		bool sample_traversal)
	{
		using State = EResourceState;
		const auto& hierarchy = *scene.hierarchy;
		for (IBuffer* buffer : { hierarchy.nodes, hierarchy.blas.roots.get(), hierarchy.blas.arena.get() })
		{
			commands.transitionBuffer(*buffer, State::kCommon, State::kShaderResource);
		}
		commands.setPipelineState(pipeline);
		auto* native = commands.getD3D12CommandList();
		const uint32_t constants[] = { count, scene.first_world_instance, hierarchy.shared_node_bits, scene.instance_count };
		commands.setComputeRoot32BitConstants(0, 4, constants);
		native->SetComputeRootShaderResourceView(1, getBufferGpuAddress(*hierarchy.nodes));
		native->SetComputeRootShaderResourceView(2, getBufferGpuAddress(*hierarchy.blas.roots));
		native->SetComputeRootShaderResourceView(3, getBufferGpuAddress(*hierarchy.blas.arena));
		native->SetComputeRootShaderResourceView(4, getBufferGpuAddress(*hierarchy.blas.arena) + hierarchy.blas.triangle_offset);
		native->SetComputeRootUnorderedAccessView(5, getBufferGpuAddress(geometry) + getSceneTransformOffset(scene.instance_count));
		native->SetComputeRootUnorderedAccessView(6, getBufferGpuAddress(active_count ? *active_count : scratch));
		native->SetComputeRootUnorderedAccessView(7, getBufferGpuAddress(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(8, getBufferGpuAddress(hits) + hit_offset);
		native->SetComputeRootUnorderedAccessView(9, getBufferGpuAddress(scratch));
#ifndef BOREAL_DEPLOY
		if (sample_traversal)
		{
			counters.bindTraversalCounters(commands, 10);
		}
#endif
		commands.dispatch((count + kRadeonSceneTraceGroupSize - 1) / kRadeonSceneTraceGroupSize, 1, 1);
		for (IBuffer* buffer : { hierarchy.nodes, hierarchy.blas.roots.get(), hierarchy.blas.arena.get() })
		{
			commands.transitionBuffer(*buffer, State::kShaderResource, State::kCommon);
		}
		commands.bufferUavBarrier(hits);
		commands.bufferUavBarrier(scratch);
	}

	bool prepareSceneRemap()
	{
		if (!scene_remap_pipeline)
		{
			ComputePipelineDesc desc{};
			desc.shader_state.shader_name = "gi/ray_scene_hits";
			desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
			desc.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
			desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(0, 3);
			desc.resource_layout_state[3] = RootParameter::makeSRVDescriptor(1);
			scene_remap_pipeline = device.getPipelineStateManager().createPipelineState(desc);
		}
		return scene_remap_pipeline != nullptr;
	}

	void remapSceneHits(D3D12CommandList& commands, const RegisteredScene& scene, IBuffer& hits, uint32_t count, size_t offset)
	{
		PROFILE_GPU(commands, "Remap TLAS hits");
		using State = EResourceState;
		commands.bufferUavBarrier(hits);
		commands.transitionBuffer(*scene.hit_remap, State::kCommon, State::kShaderResource);
		if (scene.primitive_remap)
		{
			commands.transitionBuffer(*scene.primitive_remap, State::kCommon, State::kShaderResource);
		}
		commands.setPipelineState(*scene_remap_pipeline);
		auto* native = commands.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(0, getBufferGpuAddress(*scene.hit_remap));
		native->SetComputeRootUnorderedAccessView(1, getBufferGpuAddress(hits) + offset);
		native->SetComputeRootShaderResourceView(3, getBufferGpuAddress(scene.primitive_remap ? *scene.primitive_remap : *scene.hit_remap));
		const uint32_t primitive_count = scene.primitive_remap ? static_cast<uint32_t>(scene.primitive_remap->getDesc().size / 4) : 0;
		const uint32_t constants[] = { count, scene.instance_count, primitive_count };
		commands.setComputeRoot32BitConstants(2, 3, constants);
		commands.dispatch((count + 63) / 64, 1, 1);
		commands.bufferUavBarrier(hits);
		commands.transitionBuffer(*scene.hit_remap, State::kShaderResource, State::kCommon);
		if (scene.primitive_remap)
		{
			commands.transitionBuffer(*scene.primitive_remap, State::kShaderResource, State::kCommon);
		}
	}

	~Impl()
	{
		// Finish outstanding work before destroying scenes, counters, scratch buffers and the SDK.
		if (buffers.getLastFence() != 0)
		{
			device.waitForDirectQueue(buffers.getLastFence());
		}
	}

	D3D12RenderDevice& device;
	// Registered scenes own SDK handles and must be destroyed before the context.
	std::unique_ptr<RadeonRaysContext> sdk;
	RadeonRaysResources buffers{ device };
	ERayCompactionMode compaction_mode = ERayCompactionMode::kDisabled;
	ERaySortingMode sorting_mode = ERaySortingMode::kDisabled;
	RadeonRaysCompaction ray_compaction{ device.getPipelineStateManager(), buffers };
	RadeonRaysSorting ray_sorting{ device.getPipelineStateManager(), buffers };
	std::unordered_map<IBuffer*, RegisteredScene> registered_scenes;
	std::unordered_map<IBuffer*, std::unique_ptr<D3D12WideBvh>> wide_scenes;
	IPipelineState* scene_remap_pipeline = nullptr;
	IPipelineState* shared_wide_root_pipeline = nullptr;
	IPipelineState* shared_wide_refit_pipeline = nullptr;
	IPipelineState* surface_update_pipeline = nullptr;
	std::array<IPipelineState*, 16> shared_wide_trace_pipelines{};

#ifndef BOREAL_DEPLOY
	RadeonRaysStats counters{ device };
	RadeonRaysBLAS blas{ device, *sdk, buffers, counters };
#else
	RadeonRaysBLAS blas{ device, *sdk, buffers };
#endif
};

#ifndef BOREAL_DEPLOY
void D3D12RadeonRays::beginStats(bool enabled, uint64_t frame, bool sample_traversal)
{
	impl_->counters.beginFrame(enabled, frame, sample_traversal);
}


void D3D12RadeonRays::finishStats()
{
	impl_->counters.finishFrame();
}


const std::optional<RayTraceStats>& D3D12RadeonRays::getStats() const
{
	return impl_->counters.getStats();
}


BvhMemoryStats D3D12RadeonRays::getBufferMemory(const IBuffer& buffer) const
{
	return impl_->counters.getBufferMemory(buffer);
}

void D3D12RadeonRays::fillBvhStats(IBuffer& geometry, BvhStats& stats) const
{
	const auto wide = impl_->wide_scenes.find(&geometry);
	if (wide != impl_->wide_scenes.end())
	{
		wide->second->fillStats(stats);
	}
	const auto scene = impl_->registered_scenes.find(&geometry);
	if (scene != impl_->registered_scenes.end() && scene->second.ready && scene->second.hierarchy)
	{
		const auto& hierarchy = *scene->second.hierarchy;
		hierarchy.blas.fillStats(stats);
		stats.alternate_tlas_memory = hierarchy.memory;
		stats.alternate_roots = hierarchy.alternate_entry_count;
		stats.alternate_tlas_nodes = hierarchy.alternate_node_count;
	}
}
#endif

std::unique_ptr<D3D12RadeonRays> D3D12RadeonRays::create(IRenderDevice& render_device)
{
	auto* device = dynamic_cast<D3D12RenderDevice*>(&render_device);
	if (!device)
	{
		return nullptr;
	}

	auto sdk = RadeonRaysContext::create(*device);
	if (!sdk)
	{
		return nullptr;
	}
	auto impl = std::unique_ptr<Impl>(new Impl{ *device, std::move(sdk) });
	return std::unique_ptr<D3D12RadeonRays>(new D3D12RadeonRays(std::move(impl)));
}


bool D3D12RadeonRays::getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
	size_t& result, size_t& scratch) const
{
	return impl_->blas.getBuildSizes(vertices, indices, vertex_count, triangle_count, result, scratch);
}


bool D3D12RadeonRays::build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count,
	uint32_t triangle_count, IBuffer& result, IBuffer& scratch, size_t result_offset)
{
	return impl_->blas.build(commands, vertices, indices, vertex_count, triangle_count, result, scratch, result_offset);
}

bool D3D12RadeonRays::copyGeometry(ICommandList& commands, IBuffer& source, size_t source_offset, IBuffer& destination,
	size_t destination_offset, size_t size)
{
	return impl_->blas.copyGeometry(commands, source, source_offset, destination, destination_offset, size);
}

IBuffer* D3D12RadeonRays::buildWideBvh(ICommandList& commands, IBuffer& geometry, uint32_t triangle_count, uint32_t leaf_triangles)
{
	if (impl_->registered_scenes.contains(&geometry) || impl_->wide_scenes.contains(&geometry))
	{
		return nullptr;
	}
	auto wide = impl_->blas.buildWide(commands, geometry, triangle_count, leaf_triangles);
	if (!wide)
	{
		return nullptr;
	}
	auto* nodes = &wide->getNodes();
	impl_->wide_scenes.emplace(nodes, std::move(wide));
	return nodes;
}

bool D3D12RadeonRays::supportsInstancing() const
{
	return impl_->sdk->supportsInstancing();
}

bool D3D12RadeonRays::canBuildSharedScene(size_t instance_count, uint32_t max_triangles_per_blas)
{
	return RadeonRaysBLAS::canBuildShared(instance_count, max_triangles_per_blas);
}

bool D3D12RadeonRays::getSceneBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const
{
	return impl_->sdk->getSceneBuildSizes(instance_count, result, scratch);
}

bool D3D12RadeonRays::buildScene(ICommandList& commands, std::span<const RadeonRaysInstance> instances, IBuffer& result,
	IBuffer& scratch, IBuffer& hit_remap, IBuffer* primitive_remap, uint32_t first_world_instance)
{
	const bool shared_blas = first_world_instance != UINT32_MAX;
	if (!supportsInstancing() || instances.empty() || instances.size() > UINT32_MAX ||
		impl_->registered_scenes.contains(&result) || impl_->wide_scenes.contains(&result))
	{
		return false;
	}
	if (hit_remap.getDesc().size < instances.size() * sizeof(RadeonRaysInstanceHitRemap) ||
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
		if (!impl_->blas.prepareShared() ||
			!impl_->prepareSharedTracePipelines(first_world_instance == 0))
		{
			return false;
		}
	}
	if (!impl_->prepareSceneRemap())
	{
		return false;
	}

	auto scene = impl_->sdk->wrapBuffer(result);
	if (!scene)
	{
		return false;
	}
	// Keep even a partially recorded scene alive until releaseScene runs after its fence.
	auto& registered = impl_->registered_scenes.try_emplace(&result, std::move(scene), hit_remap, primitive_remap, count).first->second;
	auto& native_commands = static_cast<D3D12CommandList&>(commands);
	if (!impl_->sdk->buildScene(commands, instances, registered.handle, scratch, shared_blas))
	{
		return false;
	}
	registered.first_world_instance = first_world_instance;
	registered.shared_blas = shared_blas;
	registered.ready = !shared_blas || impl_->recordSharedScene(native_commands, *instances.front().geometry, registered, plan);
	return registered.ready;
}

bool D3D12RadeonRays::updateWideScene(ICommandList& commands, IBuffer& scene, std::span<const RadeonRaysInstance> local_instances,
	std::span<const RadeonRaysInstanceHitRemap> remap, const RadeonRaysSurfaceUpdates* surfaces)
{
	auto& native = static_cast<D3D12CommandList&>(commands);
	const auto entry = impl_->registered_scenes.find(&scene);
	if (native.getType() != ECommandListType::kDirect ||
		entry == impl_->registered_scenes.end() || !entry->second.ready || !entry->second.shared_blas ||
		local_instances.empty() || local_instances.size() != entry->second.first_world_instance || remap.size() != local_instances.size())
	{
		return false;
	}
	const bool update_surfaces = surfaces && !surfaces->draws.empty();
	if (update_surfaces && !impl_->validateSurfaceUpdates(*surfaces, remap))
	{
		return false;
	}
	Impl::RegisteredScene& registered = entry->second;
	Impl::SharedHierarchy& hierarchy = *registered.hierarchy;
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
		const std::optional<math::Matrix4x4> inverse = invertAffineTransform(world);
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
	impl_->refitWideRoots(native, hierarchy, registered.first_world_instance, getBufferGpuAddress(*upload.buffer) + upload.offset);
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
	copy(scene, getSceneTransformOffset(registered.instance_count), roots_bytes, transform_bytes);
	copy(*registered.hit_remap, 0, roots_bytes + transform_bytes, remap.size_bytes());
	if (update_surfaces)
	{
		impl_->updateSurfaces(native, *surfaces, roots, remap);
	}
	hierarchy.blas.instances = std::move(roots);
	return true;
}


void D3D12RadeonRays::releaseScene(IBuffer& result)
{
	impl_->registered_scenes.erase(&result);
	impl_->wide_scenes.erase(&result);
}

bool D3D12RadeonRays::trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count,
	bool closest_hit, [[maybe_unused]] ERayTraceStage stage, uint32_t second_ray_count, uint32_t first_ray,
	[[maybe_unused]] ERayTraceStage second_stage, [[maybe_unused]] IBuffer* csm_results)
{
	// SDK dispatches are ordered on the direct queue and finish with a UAV barrier.
	auto& native = static_cast<D3D12CommandList&>(commands);
	// Radeon Rays 4.1 dispatches 64 rays per group along the X dimension.
	constexpr uint32_t kMaxDispatchRays = 64 * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
	const size_t ray_offset = size_t{first_ray} * rays.getDesc().stride;
	const size_t hit_offset = size_t{first_ray} * hits.getDesc().stride;
	if (native.getType() != ECommandListType::kDirect || ray_count == 0 || ray_count > kMaxDispatchRays ||
		second_ray_count >= ray_count ||
		ray_offset + size_t{ray_count} * rays.getDesc().stride > rays.getDesc().size ||
		hit_offset + size_t{ray_count} * hits.getDesc().stride > hits.getDesc().size)
	{
		return false;
	}
	auto* trace_scratch = impl_->buffers.reserveTraceScratch(*impl_->sdk, ray_count);
	if (!trace_scratch)
	{
		return false;
	}
	IBuffer& scratch = *trace_scratch;
	const bool primary_trace = closest_hit && isPrimaryRayStage(stage) && (second_ray_count == 0 || isPrimaryRayStage(second_stage));
	const bool sort_requested = primary_trace && impl_->sorting_mode == ERaySortingMode::kOriginDirection &&
		impl_->ray_sorting.hasValidBounds();
	const bool compact_any_hit = !closest_hit && impl_->compaction_mode == ERayCompactionMode::kAnyHit;
	const bool prepared = (sort_requested || compact_any_hit) && impl_->ray_compaction.prepare(ray_count);
	const bool sorted = sort_requested && prepared && impl_->ray_sorting.prepare();
	const bool compact = sorted || (compact_any_hit && prepared);
	const auto& compaction = impl_->buffers.getCompaction();
	const auto scene = impl_->registered_scenes.find(&geometry);
	if (scene != impl_->registered_scenes.end() && !scene->second.ready)
	{
		return false;
	}
	const auto wide = impl_->wide_scenes.find(&geometry);
	IPipelineState* shared_pipeline = nullptr;
#ifndef BOREAL_DEPLOY
	bool sample_traversal = impl_->counters.prepareTrace(native);
#else
	constexpr bool sample_traversal = false;
#endif
	if (scene != impl_->registered_scenes.end() && scene->second.shared_blas)
	{
		const bool world_only = scene->second.first_world_instance == 0;
		impl_->blas.tryCompact(native, scene->second.hierarchy->blas);
		shared_pipeline = impl_->prepareSharedWideTrace(closest_hit, compact, world_only, sample_traversal);
#ifndef BOREAL_DEPLOY
		if (!shared_pipeline && sample_traversal)
		{
			sample_traversal = false;
			shared_pipeline = impl_->prepareSharedWideTrace(closest_hit, compact, world_only, false);
		}
#endif
		if (!shared_pipeline)
		{
			LOG_WARNING("Radeon Rays", "Engine traversal unavailable for suballocated BLAS.");
			return false;
		}
	}
	RadeonRaysContext::Trace bindings;
	const auto* scene_handle = scene == impl_->registered_scenes.end() ? nullptr : &scene->second.handle;
	if (!shared_pipeline && wide == impl_->wide_scenes.end())
	{
		auto& sdk = *impl_->sdk;
		if (!scene_handle)
		{
			bindings.geometry = sdk.wrapBuffer(geometry);
		}
		bindings.rays = compact ? sdk.wrapBuffer(*compaction.rays) : sdk.wrapBuffer(rays, ray_offset);
		bindings.hits = compact ? sdk.wrapBuffer(*compaction.hits) : sdk.wrapBuffer(hits, hit_offset);
		bindings.scratch = sdk.wrapBuffer(scratch);
		if (compact)
		{
			bindings.indirect_count = sdk.wrapBuffer(*compaction.count);
		}
		bindings.stream = sdk.wrapCommands(commands);
		if ((!scene_handle && !bindings.geometry) || !bindings.rays || !bindings.hits || !bindings.scratch ||
			!bindings.stream || (compact && !bindings.indirect_count))
		{
			return false;
		}
	}
	using State = EResourceState;
	if (sorted)
	{
		impl_->ray_sorting.sortRays(native, rays, ray_count, ray_offset);
	}
	else if (compact)
	{
		impl_->ray_compaction.compactRays(native, rays, ray_count, ray_offset);
	}
	commands.transitionBuffer(scratch, State::kCommon, State::kUnorderedAccess);
	bool success = true;
	{
		PROFILE_GPU(commands, "BVH traversal");
		if (wide != impl_->wide_scenes.end())
		{
			PROFILE_GPU(commands, wide->second->getName());
			wide->second->trace(native, compact ? *compaction.rays : rays, compact ? *compaction.hits : hits, scratch,
				compact ? compaction.count.get() : nullptr, ray_count, compact ? 0 : ray_offset, compact ? 0 : hit_offset,
				closest_hit);
		}
		else if (shared_pipeline)
		{
			PROFILE_GPU(commands, "Shared Compressed BLAS");
			IBuffer& trace_rays = compact ? *compaction.rays : rays;
			IBuffer& trace_hits = compact ? *compaction.hits : hits;
			impl_->dispatchSharedWideTrace(native, *shared_pipeline, scene->second, geometry, trace_rays, trace_hits, scratch,
				compact ? compaction.count.get() : nullptr, ray_count, compact ? 0 : ray_offset, compact ? 0 : hit_offset, sample_traversal);
		}
		else
		{
			success = impl_->sdk->trace(bindings, scene_handle, ray_count, closest_hit);
		}
	}
	// The SDK binds a native compute root signature, bypassing the RHI cache.
	if (scene != impl_->registered_scenes.end())
	{
		native.restoreDescriptorHeap();
	}
	else
	{
		native.invalidateComputeBindings();
	}
	commands.transitionBuffer(scratch, State::kUnorderedAccess, State::kCommon);
	if (compact)
	{
		impl_->ray_compaction.scatterHits(native, hits, ray_count, hit_offset, closest_hit, success);
	}
	if (success && closest_hit && scene != impl_->registered_scenes.end())
	{
		impl_->remapSceneHits(native, scene->second, hits, ray_count, hit_offset);
	}
#ifndef BOREAL_DEPLOY
	if (success)
	{
		const uint32_t first_count = ray_count - second_ray_count;
		impl_->counters.countRays(native, rays, hits, first_count, closest_hit, stage, first_ray, csm_results);
		impl_->counters.countRays(native, rays, hits, second_ray_count, closest_hit, second_stage, first_ray + first_count, nullptr);
	}
#endif
	return success;
}


void D3D12RadeonRays::setCompactionMode(ERayCompactionMode mode)
{
	impl_->compaction_mode = mode;
}


void D3D12RadeonRays::setSortingMode(ERaySortingMode mode)
{
	impl_->sorting_mode = mode;
}


void D3D12RadeonRays::setSortingBounds(const math::AABB& bounds)
{
	impl_->ray_sorting.setBounds(bounds);
}

void D3D12RadeonRays::recordSubmission(uint64_t fence)
{
#ifndef BOREAL_DEPLOY
	for (auto& entry : impl_->wide_scenes)
	{
		entry.second->recordSubmission(impl_->device, fence);
	}
#endif
	for (auto& entry : impl_->registered_scenes)
	{
		auto& hierarchy = entry.second.hierarchy;
		if (!entry.second.ready || !hierarchy)
		{
			continue;
		}
		impl_->blas.recordSubmission(hierarchy->blas, fence);
#ifndef BOREAL_DEPLOY
		if (!hierarchy->alternate_readback)
		{
			continue;
		}
		if (hierarchy->alternate_fence == 0)
		{
			hierarchy->alternate_fence = fence;
		}
		if (hierarchy->alternate_fence != 0 && impl_->device.isDirectQueueComplete(hierarchy->alternate_fence))
		{
			uint32_t counts[2]{};
			if (hierarchy->alternate_readback->read(counts, sizeof(counts)))
			{
				hierarchy->alternate_entry_count = counts[0];
				hierarchy->alternate_node_count = counts[1];
				impl_->device.getResourceManager().releaseBuffer(*hierarchy->alternate_readback);
				hierarchy->alternate_readback = nullptr;
			}
		}
#endif
	}
#ifndef BOREAL_DEPLOY
	impl_->counters.recordSubmission(fence);
#endif
	impl_->buffers.recordSubmission(fence);
	impl_->sdk->recordSubmission(fence);
}


D3D12RadeonRays::~D3D12RadeonRays() = default;


D3D12RadeonRays::D3D12RadeonRays(std::unique_ptr<Impl> impl)
	: impl_(std::move(impl))
{
}

}  // namespace render
