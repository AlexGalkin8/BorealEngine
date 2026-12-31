#include "../../source/render/source/interface/d3d12/d3d12radeonrays.hpp"
#include "../../source/render/source/interface/d3d12/d3d12renderdevice.hpp"
#include "../../source/render/source/interface/d3d12/d3d12buffer.hpp"
#include "../../source/render/source/interface/d3d12/d3d12commandlist.hpp"
#include "../../source/render/source/interface/d3d12/radeonrayscompaction.hpp"
#include "../../source/render/source/interface/d3d12/radeonraysresources.hpp"
#include "../../shaders/shared/ray_traversal.hlsli"
#include "../../source/render/source/raytracing/raytracinggeometry.hpp"
#include "../../source/render/source/raytracing/raytracingpartition.hpp"
#include "../../source/render/source/raytracing/raytracingscene.hpp"
#include "../../source/render/source/pipelinestatemanager.hpp"
#include "../../source/render/source/rendermeshcache.hpp"
#include "../../source/render/source/staticmeshdraw.hpp"

#include <engine/math/aabb.h>
#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/gpuresourcemanager.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <numeric>
#include <random>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>


namespace {

using namespace render;
using State = EResourceState;
constexpr uint32_t kMiss = UINT32_MAX;
constexpr uint32_t kRayCount = 1027;
constexpr uint32_t kRayOffset = 3;
constexpr auto kStructuredUav = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;

using Ray = RayTracingRay;
using Hit = RayTracingHit;

void check(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}


struct TestContext
{
	IRenderDevice& device;
	IRayTracing& tracer;
	std::vector<UniqueBuffer> buffers;

	IRayScheduling& scheduling() const
	{
		auto* scheduling = tracer.getRayScheduling();
		check(scheduling != nullptr, "Expected ray scheduling support");
		return *scheduling;
	}

	IBuffer& allocate(size_t size, uint32_t stride, EBufferUsage usage)
	{
		auto buffer = device.getResourceManager().createUniqueBuffer({ size, 0, stride, usage });
		if (!buffer)
		{
			throw std::runtime_error("GPU buffer allocation failed");
		}
		buffers.push_back(std::move(buffer));
		return *buffers.back();
	}

	ICommandList& beginDirect(const char* name)
	{
		ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, name);
		check(commands != nullptr, name);
		return *commands;
	}

	void flush(ICommandList& commands)
	{
		check(device.submitCommandList(commands), "Could not submit the BVH test commands");
		const QueueFence fence = device.executeCommandLists(ECommandListType::kDirect);
		check(fence.valid(), "BVH test execution failed");
		tracer.recordSubmission(fence.value);
		check(device.waitForFence(fence), "BVH test commands did not complete");
	}

	template<typename T>
	void upload(ICommandList& commands, IBuffer& buffer, const std::vector<T>& data, State state)
	{
		if (!commands.uploadBuffer(buffer, data.data(), data.size() * sizeof(T)))
		{
			throw std::runtime_error("Upload failed");
		}
		commands.transitionBuffer(buffer, State::kShaderResource, state);
	}

	template<typename T>
	std::vector<T> trace(IBuffer& geometry, IBuffer& rays, ERayCompactionMode compaction, ERaySortingMode sorting,
		ERayTraceStage stage = std::is_same_v<T, Hit> ? ERayTraceStage::kGiPrimary : ERayTraceStage::kGiSun,
		uint32_t count = kRayCount)
	{
		constexpr bool closest = std::is_same_v<T, Hit>;
		scheduling().setCompactionMode(compaction);
		scheduling().setSortingMode(sorting);
		std::vector<T> result(count + kRayOffset);
		const size_t bytes = result.size() * sizeof(T);
		IBuffer& hits = allocate(bytes, sizeof(T), kStructuredUav);
		IBuffer& readback = allocate(bytes, 0, EBufferUsage::kCpuRead);
		ICommandList& commands = beginDirect("Wide BVH check trace");
		for (IBuffer* buffer : { &geometry, &rays, &hits })
		{
			commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
		}
		const RayTraceBatch batch{ geometry, rays, hits, count, stage, kRayOffset };
		if (!(closest ? tracer.traceClosestHit(commands, batch) : tracer.traceAnyHit(commands, batch)))
		{
			throw std::runtime_error("Ray trace failed");
		}
		commands.transitionBuffer(hits, State::kUnorderedAccess, State::kCopySrc);
		commands.copyBufferToReadback(hits, readback, bytes);
		commands.transitionBuffer(rays, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(geometry, State::kUnorderedAccess, State::kCommon);
		flush(commands);
		if (!readback.read(result.data(), bytes))
		{
			throw std::runtime_error("Hit readback failed");
		}
		return result;
	}
};

struct RadeonTestContext : TestContext
{
	RadeonTestContext(IRenderDevice& render_device, D3D12RadeonRays& backend)
		: TestContext{ render_device, backend }
		, radeon(backend)
	{
	}

	D3D12RadeonRays& radeon;
};


void compareClosest(const std::vector<Hit>& expected, const std::vector<Hit>& actual)
{
	for (uint32_t i = kRayOffset; i < expected.size(); ++i)
	{
		const Hit& a = expected[i];
		const Hit& b = actual[i];
		if (a.instance != b.instance || (a.instance != kMiss &&
			(a.primitive != b.primitive || !std::isfinite(a.uv[0]) || !std::isfinite(a.uv[1]) ||
				!std::isfinite(b.uv[0]) || !std::isfinite(b.uv[1]) ||
				std::abs(a.uv[0] - b.uv[0]) > 1e-5f || std::abs(a.uv[1] - b.uv[1]) > 1e-5f)))
		{
			std::fprintf(stderr, "Closest mismatch at ray %u: expected %u/%u, got %u/%u.\n", i, a.instance, a.primitive, b.instance, b.primitive);
			throw std::runtime_error("Closest hit mismatch");
		}
	}
}

void compareAny(const std::vector<uint32_t>& expected, const std::vector<uint32_t>& actual)
{
	for (uint32_t i = kRayOffset; i < expected.size(); ++i)
	{
		if ((expected[i] == kMiss) != (actual[i] == kMiss))
		{
			throw std::runtime_error("Any hit visibility mismatch");
		}
	}
}

void checkTreeletRestructure(TestContext& test)
{
	struct BinaryNode
	{
		uint32_t child0, child1, parent, update;
		std::array<float, 3> min0, max0, min1, max1;
	};
	static_assert(sizeof(BinaryNode) == 64);
	// Each original pair spans the two distant clusters. The optimal four-root
	// treelet instead pairs the neighboring triangles.
	std::vector<BinaryNode> input(7);
	input[0] = { 1, 2, kMiss, 0, { 0, 0, 1 }, { 101, 1, 1 }, { 2, 0, 1 }, { 103, 1, 1 } };
	input[1] = { 3, 5, 0, 0, { 0, 0, 1 }, { 1, 1, 1 }, { 100, 0, 1 }, { 101, 1, 1 } };
	input[2] = { 4, 6, 0, 0, { 2, 0, 1 }, { 3, 1, 1 }, { 102, 0, 1 }, { 103, 1, 1 } };
	const std::array<float, 4> positions{ 0, 2, 100, 102 };
	for (uint32_t i = 0; i < positions.size(); ++i)
	{
		const float x = positions[i];
		input[3 + i] = { kMiss, i, 1 + (i & 1), 0, { x, 0, 1 }, { x + 1, 0, 1 }, { x, 1, 1 }, {} };
	}
	const size_t bytes = input.size() * sizeof(BinaryNode);
	IBuffer& arena = test.allocate(bytes, sizeof(BinaryNode), kStructuredUav);
	IBuffer& arrivals = test.allocate(3 * sizeof(uint32_t), sizeof(uint32_t), kStructuredUav);
	const std::vector<uint32_t> zeros(7);
	IBuffer& counters = test.allocate(zeros.size() * sizeof(uint32_t), sizeof(uint32_t), kStructuredUav);
	IBuffer& nodes_readback = test.allocate(bytes, 0, EBufferUsage::kCpuRead);
	IBuffer& counts_readback = test.allocate(zeros.size() * sizeof(uint32_t), 0, EBufferUsage::kCpuRead);

	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "raytracing/bvh/radeon_treelet_optimize";
	desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 2);
	for (uint32_t slot = 0; slot < 3; ++slot)
	{
		desc.resource_layout_state[slot + 1] = RootParameter::makeUAVDescriptor(slot);
	}
	auto init_desc = desc;
	init_desc.shader_state.addDefine(L"TREELET_INIT", L"1");
	desc.shader_state.addDefine(L"TREELET_BUILD_STATS", L"1");
	IPipelineState* optimize = test.device.getPipelineStateManager().createPipelineState(desc);
	IPipelineState* init = test.device.getPipelineStateManager().createPipelineState(init_desc);
	if (!init || !optimize)
	{
		throw std::runtime_error("Treelet fixture pipeline creation failed");
	}

	ICommandList& commands = test.beginDirect("Optimize crossed treelet");
	test.upload(commands, arena, input, State::kUnorderedAccess);
	test.upload(commands, counters, zeros, State::kUnorderedAccess);
	commands.transitionBuffer(arrivals, State::kCommon, State::kUnorderedAccess);
	auto* native = static_cast<D3D12CommandList&>(commands).getD3D12CommandList();
	const auto address = [](IBuffer& buffer) { return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress(); };
	for (IPipelineState* pipeline : { init, optimize })
	{
		commands.setPipelineState(*pipeline);
		native->SetComputeRootUnorderedAccessView(1, address(arena));
		native->SetComputeRootUnorderedAccessView(2, address(arrivals));
		native->SetComputeRootUnorderedAccessView(3, address(counters));
		const uint32_t constants[] = { 3, 0 };
		commands.setComputeRoot32BitConstants(0, 2, constants);
		commands.dispatch(1, 1, 1);
		commands.bufferUavBarrier(arena);
		commands.bufferUavBarrier(arrivals);
		commands.bufferUavBarrier(counters);
	}
	commands.transitionBuffer(arena, State::kUnorderedAccess, State::kCopySrc);
	commands.transitionBuffer(counters, State::kUnorderedAccess, State::kCopySrc);
	commands.copyBufferToReadback(arena, nodes_readback, bytes);
	commands.copyBufferToReadback(counters, counts_readback, zeros.size() * sizeof(uint32_t));
	test.flush(commands);

	std::vector<BinaryNode> result(input.size());
	std::array<uint32_t, 7> stats{};
	if (!nodes_readback.read(result.data(), bytes) || !counts_readback.read(stats.data(), sizeof(stats)) ||
		stats[5] != 1 || stats[6] != 1)
	{
		throw std::runtime_error("Crossed treelet was not restructured");
	}
	const BinaryNode& root = result[0];
	if (root.parent != kMiss || root.child0 == root.child1 || root.child0 < 1 || root.child0 > 2 ||
		root.child1 < 1 || root.child1 > 2 || root.max0[0] - root.min0[0] > 3.0f || root.max1[0] - root.min1[0] > 3.0f)
	{
		throw std::runtime_error("Treelet root does not contain the optimal neighboring pairs");
	}
	std::array<bool, 4> seen{};
	for (uint32_t child : { root.child0, root.child1 })
	{
		const BinaryNode& branch = result[child];
		if (branch.parent != 0)
		{
			throw std::runtime_error("Treelet branch parent is invalid");
		}
		for (uint32_t leaf : { branch.child0, branch.child1 })
		{
			if (leaf < 3 || leaf >= result.size() || seen[leaf - 3])
			{
				throw std::runtime_error("Treelet primitive coverage is invalid");
			}
			seen[leaf - 3] = true;
			const BinaryNode& a = input[leaf];
			const BinaryNode& b = result[leaf];
			if (b.parent != child || b.child0 != kMiss || a.child1 != b.child1 ||
				a.min0 != b.min0 || a.max0 != b.max0 || a.min1 != b.min1)
			{
				throw std::runtime_error("Treelet leaf was corrupted");
			}
		}
	}
	std::puts("Crossed four-triangle treelet reconstructed optimal pairs and preserved all leaves.");
}

UniqueBuffer buildTestGeometry(TestContext& test, const std::vector<std::array<float, 3>>& positions)
{
	const uint32_t triangle_count = static_cast<uint32_t>(positions.size() / 3);
	std::vector<uint32_t> indices(positions.size());
	std::iota(indices.begin(), indices.end(), 0u);
	IBuffer& vertices = test.allocate(positions.size() * sizeof(positions[0]), sizeof(positions[0]), kStructuredUav);
	IBuffer& index_buffer = test.allocate(indices.size() * sizeof(uint32_t), sizeof(uint32_t), kStructuredUav);
	size_t result_size = 0;
	size_t scratch_size = 0;
	if (!test.tracer.getBLASBuildSizes(vertices, index_buffer, triangle_count * 3, triangle_count, result_size, scratch_size))
	{
		throw std::runtime_error("BVH size query failed");
	}
	auto result = test.device.getResourceManager().createUniqueBuffer({ result_size, 0, sizeof(uint32_t), EBufferUsage::kUnorderedAccess });
	if (!result)
	{
		throw std::runtime_error("BVH allocation failed");
	}
	IBuffer& geometry = *result;
	IBuffer& scratch = test.allocate(scratch_size, sizeof(uint32_t), EBufferUsage::kUnorderedAccess);
	ICommandList& build = test.beginDirect("Build check geometry");
	test.upload(build, vertices, positions, State::kUnorderedAccess);
	test.upload(build, index_buffer, indices, State::kUnorderedAccess);
	build.transitionBuffer(geometry, State::kCommon, State::kUnorderedAccess);
	build.transitionBuffer(scratch, State::kCommon, State::kUnorderedAccess);
	if (!test.tracer.buildBLAS(build, vertices, index_buffer, triangle_count * 3, triangle_count, geometry, scratch))
	{
		throw std::runtime_error("Binary BVH build failed");
	}
	build.transitionBuffer(geometry, State::kUnorderedAccess, State::kCommon);
	test.flush(build);
	return result;
}

// Run before the other traces so the second batch must grow both scratch and compaction buffers.
void checkTraceBufferGrowth(TestContext& test)
{
	constexpr uint32_t first_count = 64;
	constexpr uint32_t second_count = 256;
	auto geometry_owner = buildTestGeometry(test, { { 0, 0, 1 }, { 1, 0, 1 }, { 0, 1, 1 } });
	IBuffer& geometry = *geometry_owner;
	std::vector<Ray> rays(first_count + second_count);
	for (size_t i = 0; i < rays.size(); ++i)
	{
		rays[i] = { { i % 2 == 0 ? 0.25f : 2.0f, 0.25f, 0 }, 0.001f, { 0, 0, 1 }, 10.0f };
	}

	std::array<uint32_t, first_count + second_count> results{};
	IBuffer& ray_buffer = test.allocate(rays.size() * sizeof(Ray), sizeof(Ray), kStructuredUav);
	IBuffer& hits = test.allocate(sizeof(results), sizeof(uint32_t), kStructuredUav);
	IBuffer& readback = test.allocate(sizeof(results), 0, EBufferUsage::kCpuRead);
	ICommandList& commands = test.beginDirect("Grow ray buffers within one submission");
	test.upload(commands, ray_buffer, rays, State::kUnorderedAccess);
	commands.transitionBuffer(geometry, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(hits, State::kCommon, State::kUnorderedAccess);
	// The closest-hit shader would overwrite a 32-bit visibility buffer.
	if (test.tracer.traceClosestHit(commands, { geometry, ray_buffer, hits, first_count, ERayTraceStage::kGiPrimary }))
	{
		throw std::runtime_error("Closest hit accepted an any-hit buffer");
	}
	test.scheduling().setCompactionMode(ERayCompactionMode::kAnyHit);
	if (!test.tracer.traceAnyHit(commands, { geometry, ray_buffer, hits, first_count, ERayTraceStage::kGiSun }) ||
		!test.tracer.traceAnyHit(commands, { geometry, ray_buffer, hits, second_count, ERayTraceStage::kGiSun, first_count }))
	{
		throw std::runtime_error("Trace buffer growth failed");
	}
	commands.transitionBuffer(hits, State::kUnorderedAccess, State::kCopySrc);
	commands.copyBufferToReadback(hits, readback, sizeof(results));
	test.flush(commands);
	if (!readback.read(results.data(), sizeof(results)))
	{
		throw std::runtime_error("Trace buffer growth readback failed");
	}
	for (size_t i = 0; i < results.size(); ++i)
	{
		if ((results[i] != kMiss) != (i % 2 == 0))
		{
			throw std::runtime_error("Growing trace buffers corrupted a batch");
		}
	}
	std::puts("Trace buffer growth within one submission passed.");
}

void checkGeometry(RadeonTestContext& test, const std::vector<std::array<float, 3>>& positions,
	const std::vector<Ray>& rays, std::span<const uint32_t> known_primitives = {})
{
	const uint32_t triangle_count = static_cast<uint32_t>(positions.size() / 3);
	auto geometry_owner = buildTestGeometry(test, positions);
	IBuffer& geometry = *geometry_owner;
	IBuffer& ray_buffer = test.allocate(rays.size() * sizeof(Ray), sizeof(Ray), kStructuredUav);
	ICommandList& upload = test.beginDirect("Upload check rays");
	test.upload(upload, ray_buffer, rays, State::kCommon);
	test.flush(upload);

	using Compaction = ERayCompactionMode;
	using Sorting = ERaySortingMode;
	const auto expected_closest = test.trace<Hit>(geometry, ray_buffer, Compaction::kDisabled, Sorting::kDisabled);
	const auto expected_any = test.trace<uint32_t>(geometry, ray_buffer, Compaction::kDisabled, Sorting::kDisabled);
	if (std::none_of(expected_closest.begin() + kRayOffset, expected_closest.end(), [](const Hit& hit) { return hit.instance != kMiss; }))
	{
		throw std::runtime_error("Reference scene did not produce any hits");
	}
	for (size_t i = 0; i < known_primitives.size(); ++i)
	{
		const Hit& reference = expected_closest[kRayOffset + i];
		const uint32_t primitive = reference.instance == kMiss ? kMiss : reference.primitive;
		if (primitive != known_primitives[i] || (expected_any[kRayOffset + i] == kMiss) != (known_primitives[i] == kMiss))
		{
			throw std::runtime_error("Reference result differs from the known geometric intersection");
		}
	}
	struct QueryMode
	{
		Compaction compaction;
		Sorting sorting;
	};
	const QueryMode queries[] = { { Compaction::kDisabled, Sorting::kDisabled }, { Compaction::kAnyHit, Sorting::kDisabled },
		{ Compaction::kAnyHit, Sorting::kOriginDirection } };
	for (const uint32_t leaf_triangles : { 1u, 2u, 4u, 8u })
	{
		auto source_owner = buildTestGeometry(test, positions);
		IBuffer& source = *source_owner;
		ICommandList& convert = test.beginDirect("Convert check BVH");
		convert.transitionBuffer(source, State::kCommon, State::kUnorderedAccess);
		auto* nodes = test.tracer.getBvhOptimization()->optimizeBLAS(convert, source, triangle_count, leaf_triangles);
		if (!nodes || nodes == &source)
		{
			throw std::runtime_error("Wide conversion failed");
		}
		convert.transitionBuffer(source, State::kUnorderedAccess, State::kCommon);
		test.flush(convert);
		// The conversion fence has completed. Every traversal below must be independent of the source.
		source_owner.reset();
		for (const QueryMode query : queries)
		{
			compareClosest(expected_closest, test.trace<Hit>(*nodes, ray_buffer, query.compaction, query.sorting));
			if (query.sorting == Sorting::kDisabled)
			{
				compareAny(expected_any, test.trace<uint32_t>(*nodes, ray_buffer, query.compaction, query.sorting));
			}
		}
		std::printf("Compressed BVH4 (leaf budget %u) passed %u triangles (direct, compacted and sorted rays).\n",
			leaf_triangles, triangle_count);
#ifndef BOREAL_DEPLOY
		BvhStats stats{};
		test.tracer.fillBvhStats(*nodes, stats);
		if (!stats.wide_nodes || !stats.wide_leaves || !stats.wide_records ||
			*stats.wide_records > stats.wide_record_capacity)
		{
			throw std::runtime_error("Wide BVH build counters unavailable or out of range");
		}
		const uint32_t min_leaves = (triangle_count + leaf_triangles - 1) / leaf_triangles;
		const auto total_memory = stats.getTotalMemory();
		if (*stats.wide_leaves < min_leaves || *stats.wide_leaves > triangle_count ||
			*stats.wide_records != *stats.wide_nodes || total_memory.allocated_bytes < total_memory.buffer_bytes ||
			stats.wide_memory.buffer_bytes < uint64_t{ triangle_count } * 40 || stats.binary_memory.buffer_bytes != 0)
		{
			throw std::runtime_error("Invalid BVH node counts or memory accounting");
		}
#endif
		test.tracer.releaseScene(*nodes);
	}
	compareClosest(expected_closest, test.trace<Hit>(geometry, ray_buffer, Compaction::kDisabled, Sorting::kDisabled));
}

enum class ESceneKind
{
	kNative,
	kSharedWide
};

IBuffer& buildTestScene(RadeonTestContext& test, std::span<const RayTracingInstance> instances, ESceneKind kind,
	uint32_t first_world_instance, bool mirrored_first = false, const std::vector<uint32_t>& primitive_ids = {})
{
	const uint32_t instance_count = static_cast<uint32_t>(instances.size());
	size_t tlas_bytes = 0;
	size_t temp_bytes = 0;
	if (!test.tracer.getTLASBuildSizes(instance_count, tlas_bytes, temp_bytes))
	{
		throw std::runtime_error("TLAS size query failed");
	}
	IBuffer& tlas = test.allocate(tlas_bytes, sizeof(uint32_t), EBufferUsage::kUnorderedAccess);
	IBuffer& temp = test.allocate(temp_bytes, sizeof(uint32_t), EBufferUsage::kUnorderedAccess);
	std::vector<RayTracingInstanceHitRemap> remap;
	uint32_t first_triangle = 0;
	for (const RayTracingInstance& instance : instances)
	{
		remap.push_back({ first_triangle, instance.triangle_count, mirrored_first && remap.empty() ? 1u : 0u, primitive_ids.empty() ? 0u : 1u });
		first_triangle += instance.triangle_count;
	}
	IBuffer& map = test.allocate(remap.size() * sizeof(remap[0]), sizeof(remap[0]), EBufferUsage::kStructured);
	ICommandList& commands = test.beginDirect("Build alternate-root check TLAS");
	test.upload(commands, map, remap, State::kCommon);
	IBuffer* primitives = nullptr;
	if (!primitive_ids.empty())
	{
		primitives = &test.allocate(primitive_ids.size() * sizeof(uint32_t), sizeof(uint32_t), EBufferUsage::kStructured);
		test.upload(commands, *primitives, primitive_ids, State::kCommon);
	}
	commands.transitionBuffer(tlas, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(temp, State::kCommon, State::kUnorderedAccess);

	// Treelet optimization rewrites the binary BLAS in place. Existing TLAS references must keep their original subtrees.
	std::vector<RayTracingInstance> wide_instances;
	IBuffer& source = *instances.front().geometry;
	if (kind == ESceneKind::kSharedWide)
	{
		const size_t bytes = source.getDesc().size;
		IBuffer& copy = test.allocate(bytes, 64, kStructuredUav);
		commands.transitionBuffer(source, State::kCommon, State::kCopySrc);
		commands.transitionBuffer(copy, State::kCommon, State::kCopyDest);
		if (!test.radeon.copyGeometry(commands, source, 0, copy, 0, bytes))
		{
			throw std::runtime_error("Shared wide BLAS input copy failed");
		}
		commands.transitionBuffer(source, State::kCopySrc, State::kCommon);
		commands.transitionBuffer(copy, State::kCopyDest, State::kShaderResource);
		wide_instances.assign(instances.begin(), instances.end());
		for (RayTracingInstance& instance : wide_instances)
		{
			instance.geometry = &copy;
		}
		instances = wide_instances;
	}
	else
	{
		commands.transitionBuffer(source, State::kCommon, State::kShaderResource);
	}
	const uint32_t first_world = kind == ESceneKind::kNative ? UINT32_MAX : first_world_instance;
	if (!test.tracer.buildTLAS(commands, instances, tlas, temp, map, primitives, first_world))
	{
		throw std::runtime_error("TLAS build failed");
	}
	commands.transitionBuffer(tlas, State::kUnorderedAccess, State::kCommon);
	commands.transitionBuffer(*instances.front().geometry, State::kShaderResource, State::kCommon);
	test.flush(commands);
	return tlas;
}

void checkSingleTriangle(RadeonTestContext& test, const std::vector<std::array<float, 3>>& positions, const math::Matrix4x4& world,
	std::span<const Ray> samples)
{
	auto geometry_owner = buildTestGeometry(test, positions);
	IBuffer& geometry = *geometry_owner;
	const RayTracingInstance instances[] = { { &geometry, world, 1 } };
	const uint32_t first_world = world == math::Matrix4x4::identity() ? 0u : 1u;
	std::vector<Ray> rays(kRayCount + kRayOffset);
	std::copy(samples.begin(), samples.end(), rays.begin() + kRayOffset);
	IBuffer& ray_buffer = test.allocate(rays.size() * sizeof(Ray), sizeof(Ray), kStructuredUav);
	ICommandList& upload = test.beginDirect("Upload single-triangle rays");
	test.upload(upload, ray_buffer, rays, State::kCommon);
	test.flush(upload);

	using C = ERayCompactionMode;
	using S = ERaySortingMode;
	IBuffer& baseline = buildTestScene(test, instances, ESceneKind::kNative, first_world);
	const std::vector<Hit> closest = test.trace<Hit>(baseline, ray_buffer, C::kDisabled, S::kDisabled);
	const std::vector<uint32_t> any = test.trace<uint32_t>(baseline, ray_buffer, C::kDisabled, S::kDisabled);
	test.tracer.releaseScene(baseline);
	for (size_t i = kRayOffset; i < kRayOffset + samples.size(); ++i)
	{
		if (closest[i].instance != 0 || closest[i].primitive != 0 || any[i] == kMiss)
		{
			throw std::runtime_error("Native traversal missed a known single-triangle intersection");
		}
	}
	IBuffer& scene = buildTestScene(test, instances, ESceneKind::kSharedWide, first_world);
	for (const C compaction : { C::kDisabled, C::kAnyHit })
	{
		compareClosest(closest, test.trace<Hit>(scene, ray_buffer, compaction, S::kDisabled));
		compareAny(any, test.trace<uint32_t>(scene, ray_buffer, compaction, S::kDisabled));
	}
	test.tracer.releaseScene(scene);
}

void checkPendingGroupsAndRemap(RadeonTestContext& test)
{
	// Most layer bounds overlap the ray at x=0.8, but only the middle triangle covers it.
	// Force backtracking through pending BLAS siblings on both a mirrored and a world-space instance.
	constexpr uint32_t kLayers = 128;
	std::vector<std::array<float, 3>> positions;
	for (uint32_t i = 0; i < kLayers; ++i)
	{
		const float z = static_cast<float>(i + 1);
		const float width = i == kLayers / 2 ? 1.5f : 1.0f;
		positions.insert(positions.end(), { { 0, 0, z }, { width, 0, z }, { 0, 1, z } });
	}
	auto geometry = buildTestGeometry(test, positions);
	auto mirrored = math::Matrix4x4::identity();
	mirrored.m00 = -1.0f;
	mirrored.m03 = 4.0f;
	const RayTracingInstance instances[] = { { geometry.get(), mirrored, kLayers }, { geometry.get(), math::Matrix4x4::identity(), kLayers } };
	std::vector<Ray> rays(kRayOffset + kRayCount);
	for (uint32_t i = kRayOffset; i < rays.size(); ++i)
	{
		const bool reverse = (i & 1u) != 0;
		const float x = (i & 2u) != 0 ? 0.8f : 0.1f;
		rays[i] = { { (i & 4u) != 0 ? 4.0f - x : x, 0.35f, reverse ? 130.0f : 0.0f }, 0.001f,
			{ 0, 0, reverse ? -1.0f : 1.0f }, i % 7 == 0 ? 0.0f : 140.0f };
	}
	IBuffer& buffer = test.allocate(rays.size() * sizeof(Ray), sizeof(Ray), kStructuredUav);
	ICommandList& upload = test.beginDirect("Upload layered traversal rays");
	test.upload(upload, buffer, rays, State::kCommon);
	test.flush(upload);

	using C = ERayCompactionMode;
	using S = ERaySortingMode;
	IBuffer& reference = buildTestScene(test, instances, ESceneKind::kNative, 1, true);
	auto expected = test.trace<Hit>(reference, buffer, C::kDisabled, S::kDisabled);
	const auto visibility = test.trace<uint32_t>(reference, buffer, C::kDisabled, S::kDisabled);
	test.tracer.releaseScene(reference);

	// Leave the final primitive out of the table. Only closest-hit remapping must reject it.
	std::vector<uint32_t> ids(2 * kLayers - 1);
	std::iota(ids.rbegin(), ids.rend(), 1000u);
	bool rejected = false;
	bool middle = false;
	for (uint32_t i = kRayOffset; i < expected.size(); ++i)
	{
		Hit& hit = expected[i];
		if (hit.instance == kMiss) continue;
		middle |= hit.primitive % kLayers == kLayers / 2;
		if (hit.primitive >= ids.size())
		{
			hit.instance = kMiss;
			rejected = true;
			continue;
		}
		hit.primitive = ids[hit.primitive];
	}
	if (!rejected || !middle)
	{
		throw std::runtime_error("Missing layered remap coverage");
	}

	for (const auto kind : { ESceneKind::kNative, ESceneKind::kSharedWide })
	{
		IBuffer& scene = buildTestScene(test, instances, kind, 1, true, ids);
		compareClosest(expected, test.trace<Hit>(scene, buffer, C::kDisabled, S::kDisabled));
		compareClosest(expected, test.trace<Hit>(scene, buffer, C::kDisabled, S::kOriginDirection));
		compareClosest(expected, test.trace<Hit>(scene, buffer, C::kAnyHitAndBounces, S::kDisabled, ERayTraceStage::kGiBounce));
		compareAny(visibility, test.trace<uint32_t>(scene, buffer, C::kAnyHit, S::kDisabled));
		test.tracer.releaseScene(scene);
	}
	std::puts("Layered traversal, mirrored hits and bounded primitive remapping passed.");
}


void checkConservativeBounds(RadeonTestContext& test)
{
	// Clamping the X direction to an epsilon would move the edge rays outside the box before reaching Z = 2.
	const Ray edge_rays[] = {
		{ { 0.99999f, 0.000005f, 0 }, 0.001f, { 0, 0, 1 }, 10.0f },
		{ { 0.8f, 0.1f, 0 }, 0.001f, { 0, 0, 1 }, 10.0f },
		{ { 0.99999f, 0.000005f, 0 }, 0.001f, { -1e-6f, 0, 1 }, 10.0f },
		{ { 0.99999f, 0.000005f, 0 }, 0.001f, { 1e-6f, 0, 1 }, 10.0f }
	};
	checkSingleTriangle(test, { { 0, 0, 2 }, { 1, 0, 2 }, { 0, 1, 2 } }, math::Matrix4x4::identity(), edge_rays);

	// Translating a narrow, distant BLAS back to the origin must preserve both ends of its world-space interval.
	constexpr float kOffset = 1048576.0f;
	math::Matrix4x4 translation = math::Matrix4x4::identity();
	translation.m03 = -kOffset;
	const Ray translated_rays[] = {
		{ { -1, 0.25f, -1.03125f }, 0.001f, { 0.70710678f, 0, 0.70710678f }, 10.0f },
		{ { -1, 0.25f, -1.125f }, 0.001f, { 0.70710678f, 0, 0.70710678f }, 10.0f },
		{ { -1, 0.25f, -1.05f }, 0.001f, { 0.70710678f, 0, 0.70710678f }, 10.0f },
		{ { -1, 0.25f, -1.2f }, 0.001f, { 0.70710678f, 0, 0.70710678f }, 10.0f }
	};
	checkSingleTriangle(test, { { kOffset, 0, 0 }, { kOffset + 0.375f, 0, 0 }, { kOffset, 1, 0 } }, translation, translated_rays);
	std::puts("Shared wide BVHs preserved near-parallel edge hits and translated instance bounds.");
}

void checkIndexedDispatch(TestContext& test)
{
	auto& device = static_cast<D3D12RenderDevice&>(test.device);
	RadeonRaysResources buffers(device);
	constexpr uint32_t kBatchSize = kSharedWideStackSlots + 257;
	constexpr size_t kStackBytes = size_t{ kSharedWideStackSlots } * (kWideStackCapacity - kSharedWideLocalStackSize) * sizeof(uint32_t);
	IBuffer* stack = buffers.reserveSharedWideStack(kBatchSize);
	if (!stack || stack->getDesc().size != kStackBytes || buffers.reserveSharedWideStack(1) != stack)
	{
		throw std::runtime_error("Shared traversal stack size or reuse mismatch");
	}
	std::printf("Shared stack: %zu bytes for %u rays.\n", kStackBytes, kBatchSize);
	const auto submit = [&]()
	{
		const auto fence = device.signalQueue(ECommandListType::kDirect).value;
		device.waitForDirectQueue(fence);
		buffers.recordSubmission(fence);
	};
	submit();
	for (uint32_t i = 0; i < 30; ++i)
	{
		if (buffers.reserveSharedWideStack(256) != stack) throw std::runtime_error("Premature stack trim");
		buffers.recordSubmission(0);
		submit();
	}
	const auto check_stack = [&](size_t slots)
	{
		auto* current = buffers.reserveSharedWideStack(1);
		if (!current || current->getDesc().size != slots * (kStackBytes / kSharedWideStackSlots))
		{
			throw std::runtime_error("Stack trim or idle release failed");
		}
	};
	check_stack(256);
	submit();
	for (uint32_t i = 0; i < 30; ++i) submit();
	check_stack(1);
	RadeonRaysCompaction compaction(device.getPipelineStateManager(), buffers);
	if (!compaction.prepareIndices(kBatchSize))
	{
		throw std::runtime_error("Indexed compaction unavailable");
	}
	IBuffer& indices = *buffers.getCompaction().indices;
	IBuffer& input = test.allocate(kBatchSize * sizeof(Ray), sizeof(Ray), kStructuredUav);
	IBuffer& hits = test.allocate(kBatchSize * sizeof(uint32_t), sizeof(uint32_t), kStructuredUav);
	std::vector<uint32_t> result(kRayIndexHeaderWords + kBatchSize);
	const size_t bytes = result.size() * sizeof(uint32_t);
	IBuffer& readback = test.allocate(bytes, 0, EBufferUsage::kCpuRead);

	// Reuse the same counter after a full batch. Spread active slots across the input waves.
	for (const uint32_t active : { kBatchSize, 0u, 1u, kWideTraceGroupSize - 1, kWideTraceGroupSize, kWideTraceGroupSize + 1 })
	{
		std::vector<Ray> rays(kBatchSize);
		for (uint32_t i = 0; i < active; ++i)
		{
			rays[(i * 37) % kBatchSize].max_t = 10.0f;
		}
		D3D12CommandList& commands = static_cast<D3D12CommandList&>(test.beginDirect("Check indexed dispatch"));
		test.upload(commands, input, rays, State::kUnorderedAccess);
		commands.transitionBuffer(hits, State::kCommon, State::kUnorderedAccess);
		compaction.compactIndices(commands, input, hits, kBatchSize, 0, 0, false);
		commands.transitionBuffer(indices, State::kShaderResourceIndirectArgument, State::kCopySrc);
		commands.copyBufferToReadback(indices, readback, bytes);
		commands.transitionBuffer(indices, State::kCopySrc, State::kCommon);
		commands.transitionBuffer(hits, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(input, State::kUnorderedAccess, State::kCommon);
		test.flush(commands);

		const uint32_t groups = (std::min(active, kSharedWideStackSlots) + kWideTraceGroupSize - 1) / kWideTraceGroupSize;
		if (!readback.read(result.data(), bytes) || result[0] != active || result[kRayDispatchWord] != groups ||
			result[kRayDispatchWord + 1] != 1 || result[kRayDispatchWord + 2] != 1)
		{
			throw std::runtime_error("Incorrect compacted dispatch dimensions");
		}
		for (uint32_t i = 0; i < active; ++i)
		{
			const uint32_t slot = result[kRayIndexHeaderWords + i];
			if (slot >= kBatchSize || rays[slot].max_t == 0.0f)
			{
				throw std::runtime_error("Duplicate or invalid compacted ray index");
			}
			rays[slot].max_t = 0.0f;
		}
	}
	std::puts("Shared stack size, reuse, dispatch counts and permutations passed for full, empty, sparse and group-boundary batches.");
}


void checkStackReuse(RadeonTestContext& test)
{
	// More than one full dispatch of active rays, inactive lanes, and a partial final group.
	constexpr uint32_t kCount = kSharedWideStackSlots + kSharedWideStackSlots / 4 + 13;
	auto geometry = buildTestGeometry(test, { { 0, 0, 2 }, { 1, 0, 2 }, { 0, 1, 2 } });
	const RayTracingInstance instances[] = { { geometry.get(), math::Matrix4x4::identity(), 1 } };
	IBuffer& scene = buildTestScene(test, instances, ESceneKind::kSharedWide, 0);
	std::vector<Ray> rays(kCount + kRayOffset);
	for (uint32_t i = kRayOffset; i < rays.size(); ++i)
	{
		rays[i] = { { i % 3 == 0 ? 2.0f : 0.25f, 0.25f, 0 }, 0.001f, { 0, 0, 1 }, i % 11 == 0 ? 0.0f : 10.0f };
	}
	IBuffer& input = test.allocate(rays.size() * sizeof(Ray), sizeof(Ray), kStructuredUav);
	ICommandList& upload = test.beginDirect("Upload stack reuse rays");
	test.upload(upload, input, rays, State::kCommon);
	test.flush(upload);

	using C = ERayCompactionMode;
	using S = ERaySortingMode;
	const auto sorted = test.trace<Hit>(scene, input, C::kDisabled, S::kOriginDirection, ERayTraceStage::kGiPrimary, kCount);
	for (const C mode : { C::kDisabled, C::kAnyHitAndBounces })
	{
		const auto hits = test.trace<Hit>(scene, input, mode, S::kDisabled, ERayTraceStage::kGiBounce, kCount);
		compareClosest(hits, sorted);
		const auto any = test.trace<uint32_t>(scene, input, mode, S::kDisabled, ERayTraceStage::kGiSun, kCount);
		for (uint32_t i = kRayOffset; i < rays.size(); ++i)
		{
			const uint32_t expected = i % 3 && i % 11 ? 0u : kMiss;
			if (hits[i].instance != expected || any[i] != expected || (expected == 0 && hits[i].primitive != 0))
			{
				throw std::runtime_error("Incorrect hit across a shared traversal stack boundary");
			}
		}
	}
	test.tracer.releaseScene(scene);
	std::printf("Direct, sorted and compacted queries passed for %u rays.\n", kCount);
}


void checkIndexedBatches(TestContext& test, IBuffer& geometry, const std::vector<Ray>& rays)
{
	using C = ERayCompactionMode;
	using S = ERaySortingMode;
	// Exercise the last index after the dispatch header, then reset to zero active lanes.
	for (const float distance : { 10.0f, 0.0f })
	{
		auto batch = rays;
		for (auto& ray : batch)
		{
			ray.max_t = distance;
		}
		IBuffer& buffer = test.allocate(batch.size() * sizeof(Ray), sizeof(Ray), kStructuredUav);
		ICommandList& upload = test.beginDirect("Upload indexed ray batch");
		test.upload(upload, buffer, batch, State::kCommon);
		test.flush(upload);

		const auto closest = test.trace<Hit>(geometry, buffer, C::kDisabled, S::kDisabled);
		compareClosest(closest, test.trace<Hit>(geometry, buffer, C::kAnyHitAndBounces, S::kDisabled, ERayTraceStage::kGiBounce));
		const auto any = test.trace<uint32_t>(geometry, buffer, C::kDisabled, S::kDisabled);
		compareAny(any, test.trace<uint32_t>(geometry, buffer, C::kAnyHit, S::kDisabled, ERayTraceStage::kSpecularBounce));
	}
}


void checkAlternateRoots(RadeonTestContext& test, float world_offset = 0.0f, uint32_t triangle_count = 32)
{
	std::vector<std::array<float, 3>> positions;
	for (uint32_t index = 0; index < triangle_count; ++index)
	{
		const float x = world_offset + static_cast<float>(index) * 2.0f;
		positions.insert(positions.end(), { { x, 0, 2 }, { x + 1, 0, 2 }, { x, 1, 2 } });
	}
	std::vector<uint32_t> indices(positions.size());
	std::iota(indices.begin(), indices.end(), 0u);
	IBuffer& vertices = test.allocate(positions.size() * sizeof(positions[0]), sizeof(positions[0]), kStructuredUav);
	IBuffer& index_buffer = test.allocate(indices.size() * sizeof(uint32_t), sizeof(uint32_t), kStructuredUav);
	size_t result_size = 0;
	size_t scratch_size = 0;
	if (!test.tracer.getBLASBuildSizes(vertices, index_buffer, triangle_count * 3, triangle_count, result_size, scratch_size))
	{
		throw std::runtime_error("BLAS size query failed");
	}
	IBuffer& blas = test.allocate(result_size, sizeof(uint32_t), EBufferUsage::kUnorderedAccess);
	IBuffer& scratch = test.allocate(scratch_size, sizeof(uint32_t), EBufferUsage::kUnorderedAccess);
	ICommandList& build = test.beginDirect("Build alternate-root check BLAS");
	test.upload(build, vertices, positions, State::kUnorderedAccess);
	test.upload(build, index_buffer, indices, State::kUnorderedAccess);
	build.transitionBuffer(blas, State::kCommon, State::kUnorderedAccess);
	build.transitionBuffer(scratch, State::kCommon, State::kUnorderedAccess);
	if (!test.tracer.buildBLAS(build, vertices, index_buffer, triangle_count * 3, triangle_count, blas, scratch))
	{
		throw std::runtime_error("BLAS build failed");
	}
	build.transitionBuffer(blas, State::kUnorderedAccess, State::kCommon);
	test.flush(build);

	// Build distinct geometry into two ranges of the same resource. A lost
	// resource offset would cause the second instance to trace the dummy mesh.
	const size_t arena_offset = (result_size + 255) & ~size_t{ 255 };
	IBuffer& arena = test.allocate(arena_offset + result_size, 64, kStructuredUav);
	std::vector<std::array<float, 3>> dummy_positions = positions;
	for (auto& vertex : dummy_positions)
	{
		vertex[1] += 100.0f;
	}
	ICommandList& arena_build = test.beginDirect("Build shared BLAS ranges");
	arena_build.transitionBuffer(arena, State::kCommon, State::kUnorderedAccess);
	arena_build.transitionBuffer(scratch, State::kCommon, State::kUnorderedAccess);
	for (const bool dummy : { true, false })
	{
		test.upload(arena_build, vertices, dummy ? dummy_positions : positions, State::kUnorderedAccess);
		test.upload(arena_build, index_buffer, indices, State::kUnorderedAccess);
		if (!test.tracer.buildBLAS(arena_build, vertices, index_buffer, triangle_count * 3, triangle_count, arena, scratch,
			dummy ? 0 : arena_offset))
		{
			throw std::runtime_error("Shared BLAS range build failed");
		}
		arena_build.bufferUavBarrier(arena);
		arena_build.transitionBuffer(vertices, State::kUnorderedAccess, State::kCommon);
		arena_build.transitionBuffer(index_buffer, State::kUnorderedAccess, State::kCommon);
	}
	arena_build.transitionBuffer(arena, State::kUnorderedAccess, State::kCommon);
	arena_build.transitionBuffer(scratch, State::kUnorderedAccess, State::kCommon);
	test.flush(arena_build);

	const auto identity = math::Matrix4x4::identity();
	auto mirrored = identity;
	mirrored.m00 = -1.0f;
	mirrored.m03 = 2.0f * world_offset + 150.0f;
	mirrored.m22 = 2.0f;
	const std::array<RayTracingInstance, 2> instances{ { { &blas, mirrored, triangle_count }, { &blas, identity, triangle_count } } };
	const std::array<RayTracingInstance, 3> shared_instances{ { { &arena, mirrored, triangle_count, arena_offset },
		{ &arena, identity, triangle_count, arena_offset }, { &arena, identity, triangle_count, 0 } } };
	std::vector<Ray> rays(kRayCount + kRayOffset);
	for (uint32_t index = kRayOffset; index < rays.size(); ++index)
	{
		const float x = static_cast<float>((index - kRayOffset) % triangle_count) * 2.0f + 0.2f;
		const bool local = (index - kRayOffset) / triangle_count % 2 != 0;
		const float y = index % 5 == 0 ? 1.5f : 0.2f;
		rays[index] = { { world_offset + (local ? 150.0f - x : x), y, 0 }, 0.001f, { 0, 0, 1 },
			index % 11 == 0 ? 0.0f : 10.0f };
	}
	IBuffer& ray_buffer = test.allocate(rays.size() * sizeof(Ray), sizeof(Ray), kStructuredUav);
	ICommandList& upload_rays = test.beginDirect("Upload alternate-root check rays");
	test.upload(upload_rays, ray_buffer, rays, State::kCommon);
	test.flush(upload_rays);

	using C = ERayCompactionMode;
	using S = ERaySortingMode;
	for (const bool mixed : { false, true })
	{
		const uint32_t first_world = mixed ? 1u : 0u;
		const auto native_inputs = std::span{ instances }.subspan(mixed ? 0 : 1);
		const auto shared_inputs = std::span{ shared_instances }.subspan(mixed ? 0 : 1);
		IBuffer& baseline = buildTestScene(test, native_inputs, ESceneKind::kNative, first_world, mixed);
		IBuffer& wide_shared = buildTestScene(test, shared_inputs, ESceneKind::kSharedWide, first_world, mixed);
		const auto closest = test.trace<Hit>(baseline, ray_buffer, C::kDisabled, S::kDisabled);
		const auto any = test.trace<uint32_t>(baseline, ray_buffer, C::kDisabled, S::kDisabled);
		if (!mixed && world_offset == 0.0f && triangle_count > 1)
		{
			checkIndexedBatches(test, wide_shared, rays);
		}
		// Sorting packs primary rays and must scatter hits even when any-hit compaction is disabled.
		compareClosest(closest, test.trace<Hit>(wide_shared, ray_buffer, C::kDisabled, S::kOriginDirection));
		for (const auto stage : { ERayTraceStage::kGiBounce, ERayTraceStage::kSpecularBounce })
		{
			compareClosest(closest, test.trace<Hit>(wide_shared, ray_buffer, C::kAnyHitAndBounces, S::kDisabled, stage));
		}
		for (const auto compaction : { C::kDisabled, C::kAnyHit, C::kAnyHitAndBounces })
		{
			compareClosest(closest, test.trace<Hit>(wide_shared, ray_buffer, compaction, S::kDisabled));
			compareAny(any, test.trace<uint32_t>(wide_shared, ray_buffer, compaction, S::kDisabled));
		}
		if (!mixed)
		{
			IBuffer& single_wide = buildTestScene(test, shared_inputs.first(1), ESceneKind::kSharedWide, first_world);
			compareClosest(closest, test.trace<Hit>(single_wide, ray_buffer, C::kDisabled, S::kDisabled));
			compareAny(any, test.trace<uint32_t>(single_wide, ray_buffer, C::kAnyHit, S::kDisabled));
			test.tracer.releaseScene(single_wide);
		}
#ifndef BOREAL_DEPLOY
		BvhStats wide_stats{};
		test.tracer.fillBvhStats(wide_shared, wide_stats);
		// Each unique BLAS retains a 48-byte bounds and root record for subsequent TLAS updates.
		const uint64_t wide_bytes = wide_stats.wide_nodes.value_or(0) * uint64_t{ 48 } + 2 * (triangle_count * 40 + 48);
		if (!wide_stats.wide_nodes || wide_stats.wide_record_capacity != *wide_stats.wide_nodes ||
			(triangle_count == 1 && *wide_stats.wide_nodes != 0) ||
			wide_stats.wide_memory.buffer_bytes != wide_bytes ||
			wide_stats.alternate_tlas_memory.buffer_bytes == 0)
		{
			throw std::runtime_error("Shared compressed BLAS arena was not compacted");
		}
		if (wide_stats.alternate_tlas_memory.allocated_bytes == 0 ||
			(triangle_count > 1 && (wide_stats.alternate_roots <= (mixed ? 3u : 2u) ||
				wide_stats.alternate_tlas_nodes != wide_stats.alternate_roots - 1)))
		{
			throw std::runtime_error("Shared BLAS traversal failed to build alternate roots");
		}
		test.tracer.beginStats(true, 1, true);
		const auto sampled_stage = mixed ? ERayTraceStage::kGiBounce : ERayTraceStage::kGiPrimary;
		test.scheduling().setCompactionMode(mixed ? C::kAnyHitAndBounces : C::kDisabled);
		IBuffer& sampled_hits = test.allocate(rays.size() * sizeof(Hit), sizeof(Hit), kStructuredUav);
		ICommandList& sample = test.beginDirect("Sample alternate-root visits");
		for (IBuffer* buffer : { &wide_shared, &ray_buffer, &sampled_hits })
		{
			sample.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
		}
		if (!test.tracer.traceClosestHit(sample, { wide_shared, ray_buffer, sampled_hits, kRayCount, sampled_stage, kRayOffset }))
		{
			throw std::runtime_error("Sampled alternate-root trace failed");
		}
		sample.transitionBuffer(ray_buffer, State::kUnorderedAccess, State::kCommon);
		sample.transitionBuffer(wide_shared, State::kUnorderedAccess, State::kCommon);
		check(test.device.submitCommandList(sample), "Could not submit alternate-root sampling");
		test.tracer.finishStats();
		const QueueFence sample_fence = test.device.executeCommandLists(ECommandListType::kDirect);
		check(sample_fence.valid(), "Alternate-root sampling execution failed");
		test.tracer.recordSubmission(sample_fence.value);
		check(test.device.waitForFence(sample_fence), "Alternate-root sampling did not complete");
		test.tracer.beginStats(true, 2, true);
		const auto measured = test.tracer.getStats();
		if (!measured || measured->closest.sampled_rays == 0 || measured->closest.node_visits < measured->closest.sampled_rays)
		{
			throw std::runtime_error("Sampled alternate-root visits unavailable");
		}
		const auto& counts = measured->stages[static_cast<size_t>(sampled_stage)];
		uint32_t valid = 0;
		uint32_t hits = 0;
		for (size_t i = kRayOffset; i < rays.size(); ++i)
		{
			if (rays[i].max_t > 0.0f)
			{
				++valid;
				hits += closest[i].instance != kMiss;
			}
		}
		if (measured->frame != 1 || counts.submitted != kRayCount || counts.valid != valid || counts.hits != hits)
		{
			throw std::runtime_error("Ray counters disagree with the native closest-hit reference");
		}
		test.tracer.finishStats();
		test.tracer.beginStats(false, 0);
		if (test.tracer.getStats())
		{
			throw std::runtime_error("Disabled ray counters retained stale results");
		}
#endif
		test.tracer.releaseScene(wide_shared);
		test.tracer.releaseScene(baseline);
	}
	std::puts("Compressed wide BLAS ranges passed world-only and mirrored mixed instances.");
}


void checkHierarchy(RadeonTestContext& test, uint32_t triangle_count, bool overlapping = false, float world_offset = 0.0f)
{
	std::vector<uint32_t> order(triangle_count);
	std::iota(order.begin(), order.end(), 0u);
	std::mt19937 rng(1234);
	std::shuffle(order.begin(), order.end(), rng);
	std::vector<std::array<float, 3>> positions;
	for (uint32_t index : order)
	{
		const float x = world_offset + (overlapping ? 0.0f : static_cast<float>(index % 17) * 1.25f);
		const float y = -world_offset + (overlapping ? 0.0f : static_cast<float>(index / 17 % 17) * 1.25f);
		const float z = overlapping ? 2.0f + static_cast<float>(index) * (4.0f / static_cast<float>(triangle_count - 1)) :
			2.0f + static_cast<float>(index / 289) * 1.5f + static_cast<float>(index % 7) * 0.2f;
		positions.push_back({ x - 0.45f, y - 0.45f, z });
		positions.push_back({ x + 0.45f, y - 0.45f, z });
		positions.push_back({ x, y + 0.45f, z });
	}

	std::vector<Ray> rays(kRayCount + kRayOffset);
	for (uint32_t i = kRayOffset; i < rays.size(); ++i)
	{
		const uint32_t index = overlapping ? 0u : (i - kRayOffset) % std::min(triangle_count, 289u);
		const float x = world_offset + static_cast<float>(index % 17) * 1.25f;
		const float y = -world_offset + static_cast<float>(index / 17 % 17) * 1.25f;
		const uint32_t type = (i - kRayOffset) % 7;
		rays[i] = { { x + (type == 1 ? 0.65f : 0.05f), y + (type == 2 ? 0.6f : 0.01f), 0.0f },
			0.001f, { 0, 0, 1 }, type == 3 ? 0.0f : type == 4 ? 1.0f : 10.0f };
		if (type == 5)
		{
			rays[i].origin[2] = 8.0f;
			rays[i].direction[2] = -1.0f;
		}
		else if (type == 6)
		{
			rays[i].direction = { 0.025f, -0.035f, 1.0f };
		}
		// Exercise an empty any-hit group and an empty 512-ray closest-hit refill group.
		if ((i - kRayOffset) / 128 == 1 || (i - kRayOffset) / 512 == 1)
		{
			rays[i].max_t = 0.0f;
		}
	}
	checkGeometry(test, positions, rays);
}

void checkMergedLeafBounds(RadeonTestContext& test)
{
	// A horizontal and a vertical triangle leave empty space inside their combined bounds.
	const std::vector<std::array<float, 3>> positions = {
		{ -1, -1, 2 }, { 1, -1, 2 }, { 0, 1, 2 },
		{ 0, 2, 3 }, { 0, 4, 3 }, { 0, 3, 5 }
	};
	const Ray samples[] = {
		{ { 0, 0, 0 }, 0.001f, { 0, 0, 1 }, 10.0f },
		{ { 0, 1.5f, 0 }, 0.001f, { 0, 0, 1 }, 10.0f },
		{ { 0.5f, 3.5f, 0 }, 0.001f, { 0, 0, 1 }, 10.0f },
		{ { -2, 2.75f, 3.7f }, 0.001f, { 1, 0, 0 }, 10.0f },
		{ { 0, 1.5f, 8 }, 0.001f, { 0, 0, -1 }, 10.0f },
		{ { 0, 0, 0 }, 0.001f, { 0, 0, 1 }, 0.0f }
	};
	const uint32_t expected[] = { 0, kMiss, kMiss, 1, kMiss, kMiss };
	std::vector<Ray> rays(kRayCount + kRayOffset);
	for (uint32_t i = kRayOffset; i < rays.size(); ++i)
	{
		rays[i] = samples[(i - kRayOffset) % std::size(samples)];
	}
	checkGeometry(test, positions, rays, expected);
}

std::unique_ptr<RayTracingScene> createSoftwareScene(IRenderDevice& device)
{
	RayTracingSelection selection{ ERayTracingRequest::kSoftware };
	auto scene = RayTracingScene::create(device, &selection);
	check(selection.active == ERayTracingBackend::kSoftware, "Wide BVH tests require Radeon Rays");
	return scene;
}


void checkWideTransformUpdates(IRenderDevice& device, bool movable)
{
	auto scene = createSoftwareScene(device);
	if (!scene)
	{
		throw std::runtime_error("Unable to create the wide BVH transform test scene");
	}
	constexpr auto kMode = ERayTracingBvhMode::kSpatialSharedWide;
	scene->setBvhMode(kMode, kDefaultRayTracingClusterTriangles, 1);
	TestContext test{ device, scene->tracer() };
	const auto make_mesh = [&](RenderMesh& mesh, asset::LoadedMeshData& data, float start, uint32_t count)
	{
		data.vertices.resize(count * 3);
		data.indices.resize(count * 3);
		std::iota(data.indices.begin(), data.indices.end(), 0u);
		for (uint32_t i = 0; i < count * 3; ++i)
		{
			float* position = data.vertices[i].position;
			position[0] = start + static_cast<float>(i / 3) * 2.0f + (i % 3 == 1 ? 1.0f : 0.0f);
			position[1] = i % 3 == 2 ? 1.0f : 0.0f;
			position[2] = 2.0f;
		}
		// The scene reads CPU vertices and uses the GPU buffer IDs to validate the cache.
		mesh.source_geometry = &data;
		mesh.vertex_buffer = &test.allocate(4, 4, kStructuredUav);
		mesh.index_buffer = &test.allocate(4, 4, kStructuredUav);
	};
	constexpr uint32_t kStaticCount = 32;
	asset::LoadedMeshData local_data, static_data;
	RenderMesh local_mesh, static_mesh;
	make_mesh(local_mesh, local_data, 0.0f, 1);
	make_mesh(static_mesh, static_data, 10.0f, kStaticCount);
	const math::Matrix4x4 identity = math::Matrix4x4::identity();
	StaticMeshDraw draws[] = { { local_mesh, identity, {}, identity }, { static_mesh, identity, {} } };
	// A declared mover must reuse its BLAS even without previous-frame motion.
	draws[0].movable = movable;
	draws[0].motion.has_history = movable ? 0u : 1u;

	std::vector<Ray> rays(kRayCount + kRayOffset);
	for (uint32_t i = 0; i < 3 + kStaticCount; ++i)
	{
		const float x = i < 3 ? 2.0f * i - 1.0f : 10.0f + 2.0f * (i - 3);
		rays[kRayOffset + i] = { { x + 0.25f, 0.125f, 0 }, 0.001f, { 0, 0, 1 }, 10.0f };
	}
	IBuffer& ray_buffer = test.allocate(rays.size() * sizeof(Ray), sizeof(Ray), kStructuredUav);
	ICommandList& upload = test.beginDirect("Upload wide BVH motion test rays");
	test.upload(upload, ray_buffer, rays, State::kCommon);
	test.flush(upload);

	const auto prepare = [&](uint64_t revision, bool reuse)
	{
		IBuffer* previous = scene->geometry().bvh;
		const uint64_t version = scene->geometry().version;
		if (!scene->prepare(draws, revision, ERayTracingGeometryLod::kHigh) || !scene->geometry().bvh ||
			(scene->geometry().bvh == previous) != reuse || scene->geometry().version != version + 1)
		{
			throw std::runtime_error("Unexpected wide BVH reuse or geometry revision");
		}
		const FenceValue fence = device.executeDirectCommandLists();
		scene->recordSubmission(fence);
		device.waitForDirectQueue(fence);
	};
	const auto check_hits = [&](uint32_t local_ray, bool flipped, bool static_visible)
	{
		std::vector<Hit> expected(rays.size(), Hit{ {}, kMiss, kMiss });
		const std::array<float, 2> uv{ 0.25f, 0.125f };
		expected[kRayOffset + local_ray] = { flipped ? std::array{ uv[1], uv[0] } : uv, 0, 0 };
		for (uint32_t i = 0; static_visible && i < kStaticCount; ++i)
		{
			expected[kRayOffset + 3 + i] = { uv, 0, 1 + i };
		}
		IBuffer& bvh = *scene->geometry().bvh;
		constexpr auto kCompaction = ERayCompactionMode::kDisabled;
		constexpr auto kSorting = ERaySortingMode::kDisabled;
		compareClosest(expected, test.trace<Hit>(bvh, ray_buffer, kCompaction, kSorting));
		const auto any = test.trace<uint32_t>(bvh, ray_buffer, kCompaction, kSorting);
		for (size_t i = kRayOffset; i < expected.size(); ++i)
		{
			if ((expected[i].instance == kMiss) != (any[i] == kMiss))
			{
				throw std::runtime_error("Stale visibility after a wide BVH transform update");
			}
		}
		const auto stats = scene->getBvhStats();
		if (!stats || stats->mode != kMode || stats->revision != scene->geometry().version ||
			!stats->wide_nodes || stats->wide_record_capacity != *stats->wide_nodes)
		{
			throw std::runtime_error("Expected up-to-date compressed BLAS statistics");
		}
	};

	// Move once before the first trace compacts the arena. The singleton BLAS releases its reserved node,
	// shifting the static BLAS to a different offset for the next TLAS update.
	draws[0].world.m03 = -1.0f;
	prepare(1, false);
	draws[0].world.m03 = 1.0f;
	prepare(2, true);
	check_hits(1, false, true);
	draws[0].world.m00 = -2.0f;
	draws[0].world.m03 = 3.75f;
	draws[0].mirrored = true;
	prepare(3, true);
	check_hits(2, true, true);

	// Equal triangle counts alone cannot justify reuse of the local BLAS or the world-space partition.
	std::swap(local_data.indices[1], local_data.indices[2]);
	prepare(4, false);
	check_hits(2, false, true);
	draws[1].world.m23 = 20.0f;
	prepare(5, false);
	check_hits(2, false, false);
	std::puts("Wide BLAS reuse, mirrored hits, compacted offsets and geometry invalidation passed.");
}

void checkRayTracingMaterials(const ITexture& white, ITexture& texture)
{
	asset::LoadedMeshData data;
	data.vertices.resize(3);
	data.vertices[1].position[0] = 1.0f;
	data.vertices[2].position[1] = 1.0f;
	data.vertices[1].texcoord[0] = 0.25f;
	data.vertices[1].metallic_roughness_texcoord[0] = 0.75f;
	data.vertices[1].normal_texcoord[0] = 0.125f;
	data.vertices[1].tangent[0] = 1.0f;
	data.vertices[1].tangent[3] = -1.0f;
	data.indices = { 0, 0, 1, 0, 1, 2 };
	RenderMesh first;
	RenderMesh second;
	first.source_geometry = second.source_geometry = &data;
	first.base_color_texture = &texture;
	second.material_texture = &texture;
	second.normal_texture = &texture;
	second.material.normal_scale = 0.7f;
	second.material.material_texture_type = EMaterialTextureType::kMetallicRoughness;
	second.material.metallic_factor = 0.5f;
	const auto identity = math::Matrix4x4::identity();
	StaticMeshDraw draws[] = { { first, identity, {} }, { second, identity, {} } };
	draws[1].world.m00 = -1.0f;
	draws[1].mirrored = true;
	const RayTracingGeometry::Options options{ ERayTracingGeometryLod::kHigh, &white, true, true, true };
	const auto prepared = RayTracingGeometry::build(draws, options, {});
	if (!prepared)
	{
		throw std::runtime_error("Unable to prepare ray tracing materials");
	}
	const auto& surfaces = prepared->surfaces;
	if (surfaces.surface_vertices.size() != 3 || surfaces.surface_offsets != std::vector<uint32_t>{ 0, 0 } ||
		surfaces.surface_vertices[1].base_uv.x != 0.25f || surfaces.surface_vertices[1].material_uv.x != 0.75f ||
		surfaces.surface_vertices[1].normal_uv.x != 0.125f || surfaces.surface_vertices[1].tangent != 0xc00001ffu ||
		surfaces.surface_vertices[0].tangent != 0)
	{
		throw std::runtime_error("Shared surface vertex data or UVs changed");
	}
	if (surfaces.triangles.size() != 2 || surfaces.triangles[0].material != 0 || surfaces.triangles[1].material != 1 ||
		!std::ranges::equal(surfaces.triangles[0].vertices, std::array{ 0u, 1u, 2u }) ||
		!std::ranges::equal(surfaces.triangles[1].vertices, std::array{ 0u, 2u, 1u }))
	{
		throw std::runtime_error("Surface primitive order or mirrored winding changed");
	}
	if (surfaces.textures.size() != 2 || surfaces.textures[0].texture != &white || surfaces.textures[1].texture != &texture ||
		surfaces.materials.size() != 2 || surfaces.materials[0].base_color_texture != 1 || surfaces.materials[1].base_color_texture != 0 ||
		surfaces.materials[1].material_texture != 1 || surfaces.materials[1].metallic_factor != 0.5f || surfaces.materials[1].normal_x.x != -1.0f ||
		surfaces.materials[0].normal_texture != 0 || surfaces.materials[1].normal_texture != 1 || surfaces.materials[1].normal_scale != 0.7f ||
		surfaces.materials[1].tangent_x.x != -1.0f || surfaces.materials[1].world_sign != -1.0f)
	{
		throw std::runtime_error("Incorrect ray tracing material slots or mirrored normal transform");
	}
	std::puts("Ray tracing material slots, shared vertices and mirrored winding passed.");
}


void checkWideSurfaceUpdates(IRenderDevice& device)
{
	auto scene = createSoftwareScene(device);
	auto white = device.getResourceManager().createUniqueTexture({ 1, 1, 1, 1, ETextureFormat::kRGBA8_Unorm });
	if (!scene || !white)
	{
		throw std::runtime_error("Unable to create the wide BVH surface fixture");
	}
	auto texture = device.getResourceManager().createUniqueTexture({ 1, 1, 1, 1, ETextureFormat::kRGBA8_Unorm });
	if (!texture)
	{
		throw std::runtime_error("Unable to create the material fixture texture");
	}
	checkRayTracingMaterials(*white, *texture);
	texture.reset();
	scene->setBvhMode(ERayTracingBvhMode::kSpatialSharedWide, kDefaultRayTracingClusterTriangles, 1);
	TestContext test{ device, scene->tracer() };
	ICommandList& upload = test.beginDirect("Upload surface fixture");
	const uint32_t texel = 0xffffffffu;
	white->uploadPixels(&texel, sizeof(texel), &upload);
	asset::LoadedMeshData data[2];
	RenderMesh meshes[2];
	for (uint32_t i = 0; i < 2; ++i)
	{
		auto& source = data[i];
		source.vertices.resize(3);
		source.vertices[1].position[0] = 1.0f;
		source.vertices[2].position[1] = 1.0f;
		for (auto& vertex : source.vertices)
		{
			vertex.position[2] = 1.0f;
		}
		source.indices = { 0, 1, 2 };
		RenderMesh& mesh = meshes[i];
		mesh.source_geometry = &source;
		mesh.bounds_center = { 0.5f, 0.5f, 1.0f };
		mesh.bounds_half_extents = { 0.5f, 0.5f, 0.0f };
		mesh.vertex_stride = sizeof(asset::LoadedMeshData::Vertex);
		mesh.index_count = 3;
		mesh.vertex_buffer = &test.allocate(3 * mesh.vertex_stride, 0, EBufferUsage::kVertex);
		mesh.index_buffer = &test.allocate(3 * sizeof(uint32_t), 0, EBufferUsage::kIndex);
		if (!upload.uploadBuffer(*mesh.vertex_buffer, source.vertices.data(), mesh.vertex_buffer->getDesc().size) ||
			!upload.uploadBuffer(*mesh.index_buffer, source.indices.data(), mesh.index_buffer->getDesc().size))
		{
			throw std::runtime_error("Unable to upload the surface fixture geometry");
		}
	}
	test.flush(upload);

	// Put the static triangle first to exercise nonzero vertex, triangle and material offsets.
	const math::Matrix4x4 identity = math::Matrix4x4::identity();
	StaticMeshDraw draws[] = { { meshes[0], identity, {} }, { meshes[1], identity, {}, identity } };
	meshes[1].material.metallic_factor = 0.25f;
	meshes[1].material.roughness_factor = 0.75f;
	draws[1].motion.has_history = 1;
	draws[1].mirrored = true;
	auto& world = draws[1].world;
	world.m00 = -1.0f;
	world.m03 = -6.0f;
	const auto prepare = [&](uint64_t revision, uint64_t snapshot, const ITexture* texture)
	{
		if (!scene->prepare(draws, revision, ERayTracingGeometryLod::kHigh, texture, snapshot))
		{
			throw std::runtime_error("Wide BVH surface preparation failed");
		}
		const FenceValue fence = device.executeDirectCommandLists();
		scene->recordSubmission(fence);
		device.waitForDirectQueue(fence);
	};
	prepare(1, 1, white.get());
	const RayTracingSceneGeometry initial = scene->geometry();
	draws[1].previous_world = world;
	world.m00 = world.m11 = 0.0f;
	world.m01 = -3.0f;
	world.m10 = -2.0f;
	world.m22 = 4.0f;
	world.m03 = 7.0f;
	world.m13 = -4.0f;
	world.m23 = 1.0f;
	prepare(2, 1, white.get());

	const auto& updated = scene->geometry();
	if (!updated.vertices || !updated.materials || !updated.triangles || !updated.surface_vertices || !updated.bvh ||
		updated.bvh != initial.bvh || updated.vertices != initial.vertices || updated.materials != initial.materials ||
		updated.triangles != initial.triangles || updated.surface_vertices != initial.surface_vertices || updated.version != initial.version + 1 ||
		!updated.bounds.contains(math::Vector3{ 4, -6, 5 }) || updated.bounds.contains(math::Vector3{ -6, 0, 1 }))
	{
		throw std::runtime_error("Wide surface update replaced buffers or left the scene bounds or revision stale");
	}

	ICommandList& copy = test.beginDirect("Read updated wide BVH surfaces");
	const auto readback = [&](ICommandList& commands, IBuffer& buffer) -> IBuffer&
	{
		IBuffer& result = test.allocate(buffer.getDesc().size, 0, EBufferUsage::kCpuRead);
		commands.transitionBuffer(buffer, State::kCommon, State::kCopySrc);
		commands.copyBufferToReadback(buffer, result, buffer.getDesc().size);
		commands.transitionBuffer(buffer, State::kCopySrc, State::kCommon);
		return result;
	};
	IBuffer& positions = readback(copy, *updated.vertices);
	IBuffer& materials = readback(copy, *updated.materials);
	test.flush(copy);

	// Corner 1 and 2 are swapped on the mirrored draw. Normal axes are signed cofactors.
	const std::array<float, 18> expected_positions{ 0, 0, 1, 1, 0, 1, 0, 1, 1, 7, -4, 5, 4, -4, 5, 7, -6, 5 };
	std::array<float, 18> actual_positions{};
	RayTracingMaterials::SurfaceMaterial result[2]{};
	if (!positions.read(actual_positions.data(), sizeof(actual_positions)) || actual_positions != expected_positions ||
		!materials.read(result, sizeof(result)) || result[1].metallic_factor != 0.25f || result[1].roughness_factor != 0.75f ||
		result[0].normal_x != math::Vector3{ 1, 0, 0 } || result[0].normal_y != math::Vector3{ 0, 1, 0 } ||
		result[0].normal_z != math::Vector3{ 0, 0, 1 } || result[1].normal_x != math::Vector3{ 0, -12, 0 } ||
		result[1].normal_y != math::Vector3{ -8, 0, 0 } || result[1].normal_z != math::Vector3{ 0, 0, 6 } ||
		result[1].tangent_x != math::Vector3{ 0, -2, 0 } || result[1].tangent_y != math::Vector3{ -3, 0, 0 } ||
		result[1].tangent_z != math::Vector3{ 0, 0, 4 } || result[1].world_sign != -1.0f)
	{
		throw std::runtime_error("GPU surface update corrupted triangle positions, material data or normal axes");
	}
	// A new snapshot must leave the incremental path, even if the same mesh objects are still in use.
	world.m03 = 10.0f;
	prepare(3, 2, nullptr);
	if (scene->geometry().vertices)
	{
		throw std::runtime_error("A new sky-only snapshot kept stale GI surfaces");
	}
	const auto sky_version = scene->geometry().version;
	IBuffer* sky_bvh = scene->geometry().bvh;
	prepare(3, 2, white.get());
	const auto late_stats = scene->getBvhStats();
	if (scene->geometry().bvh != sky_bvh || scene->geometry().version != sky_version || !late_stats || late_stats->revision != sky_version)
	{
		throw std::runtime_error("Late surface upload replaced the hierarchy or changed its revision");
	}
	IBuffer* late_vertices = scene->geometry().vertices;
	world.m03 = 12.0f;
	prepare(4, 2, nullptr);
	if (!late_vertices || scene->geometry().vertices != late_vertices)
	{
		throw std::runtime_error("Sky-only movement dropped late GI surfaces");
	}
	ICommandList& late_copy = test.beginDirect("Read late GI surface update");
	IBuffer& late = readback(late_copy, *late_vertices);
	test.flush(late_copy);
	if (!late.read(actual_positions.data(), sizeof(actual_positions)) || actual_positions[9] != 12.0f || actual_positions[12] != 9.0f)
	{
		throw std::runtime_error("Incorrect GPU positions after late GI activation");
	}
	std::puts("Wide BVH transform updates preserved static surfaces and refreshed mirrored world positions and normal axes.");
}

void checkEmptyScene(IRenderDevice& device)
{
	std::unique_ptr<RayTracingScene> scene = createSoftwareScene(device);
	if (!scene)
	{
		throw std::runtime_error("Unable to create the scene for the empty BVH check");
	}
	scene->setBvhMode(ERayTracingBvhMode::kSpatialSharedWide, kDefaultRayTracingClusterTriangles, 1);
	constexpr ERayTracingGeometryLod kLod = ERayTracingGeometryLod::kHigh;
	const auto check_empty = [&](std::span<const StaticMeshDraw> draws, uint64_t revision)
	{
		if (scene->prepare(draws, revision, kLod) || scene->geometry().bvh || scene->getBvhStats())
		{
			throw std::runtime_error("Empty geometry retained a BVH or its statistics");
		}
		const uint64_t version = scene->geometry().version;
		if (scene->prepare(draws, revision, kLod) || scene->geometry().version != version)
		{
			throw std::runtime_error("An unchanged empty scene was rebuilt");
		}
	};
	check_empty({}, 1);
	asset::LoadedMeshData geometry;
	geometry.vertices.resize(3);
	geometry.vertices[1].position[0] = 1.0f;
	geometry.vertices[2].position[1] = 1.0f;
	geometry.indices = { 0, 1, 2 };
	RenderMesh mesh;
	mesh.source_geometry = &geometry;
	const StaticMeshDraw draws[] = { { mesh, math::Matrix4x4::identity(), {} } };
	const auto build = [&](uint64_t revision)
	{
		if (!scene->prepare(draws, revision, kLod) || !scene->geometry().bvh)
		{
			throw std::runtime_error("A new geometry revision failed to replace the empty scene");
		}
		const FenceValue fence = device.executeDirectCommandLists();
		scene->recordSubmission(fence);
		device.waitForDirectQueue(fence);
	};
	build(2);
	mesh.alpha_mode = asset::EAlphaMode::kBlend;
	check_empty(draws, 3);
	mesh.alpha_mode = asset::EAlphaMode::kOpaque;
	geometry.indices[2] = 0;
	check_empty(draws, 4);
	geometry.indices[2] = 2;
	build(5);
	std::puts("Empty, transparent and degenerate scene transitions passed.");

	// Replace a pending hierarchy before either build has a fence. Both command lists must stay valid.
	scene->setBvhMode(ERayTracingBvhMode::kCompressedWide4, kDefaultRayTracingClusterTriangles, 1);
	if (!scene->prepare(draws, 6, kLod) || !scene->geometry().bvh)
	{
		throw std::runtime_error("Unable to queue the first BVH build");
	}
	const uint64_t pending_id = scene->geometry().bvh->getID();
	check_empty({}, 7);
	scene->recordSubmission(0);
	scene->setBvhMode(ERayTracingBvhMode::kFlat, kDefaultRayTracingClusterTriangles, 1);
	build(8);
	const auto flat_stats = scene->getBvhStats();
	if (!flat_stats || flat_stats->mode != ERayTracingBvhMode::kFlat || flat_stats->revision != scene->geometry().version ||
		flat_stats->triangles != 1 || flat_stats->binary_nodes != 1)
	{
		throw std::runtime_error("Flat BVH statistics did not match the replacement hierarchy");
	}
	if (scene->geometry().bvh->getID() == pending_id)
	{
		throw std::runtime_error("Replaced hierarchy still references a retired buffer");
	}
	std::puts("BVH replacement and retirement within one submission passed.");
}

void checkRayTracingGeometry()
{
	asset::LoadedMeshData geometry;
	geometry.vertices.resize(4);
	geometry.vertices[1].position[0] = 1.0f;
	geometry.vertices[2].position[1] = 1.0f;
	geometry.vertices[3].position[2] = 1.0f;
	geometry.indices = { 0, 1, 2, 0, 2, 3 };
	asset::MeshLods lods{};
	lods[0].indices = { 0, 2, 3 };
	RenderMesh mesh;
	mesh.source_geometry = &geometry;
	mesh.source_lods = &lods;
	StaticMeshDraw draws[] = { { mesh, math::Matrix4x4::identity(), {} } };
	RayTracingGeometry::Options options{ ERayTracingGeometryLod::kLow, nullptr, true, true, false };
	const auto coarse = RayTracingGeometry::build(draws, options, {});
	if (!coarse || coarse->spatial_draws.size() != 1 || coarse->vertices.size() != 3 ||
		coarse->vertices[2].z != 1.0f || !coarse->instances.empty())
	{
		throw std::runtime_error("Missing LOD2 did not fall back to static LOD1 geometry");
	}
	draws[0].movable = true;
	options.lod = ERayTracingGeometryLod::kHigh;
	const auto movable = RayTracingGeometry::build(draws, options, {});
	if (!movable || !movable->spatial_draws.empty() || movable->instances.size() != 1 ||
		movable->blas_builds.size() != 1 || !std::ranges::equal(movable->blas_builds.front().indices, geometry.indices))
	{
		throw std::runtime_error("Movable LOD0 draw did not retain its local geometry");
	}
	lods[0].indices[2] = 4;
	options.lod = ERayTracingGeometryLod::kMedium;
	if (RayTracingGeometry::build(draws, options, {}))
	{
		throw std::runtime_error("Accepted an invalid LOD vertex index");
	}
	std::puts("Ray tracing geometry LOD and mobility checks passed.");
}


void checkRayTracingPartition()
{
	// Triangles 4 and 5 belong to a movable instance and must stay out of the static BLAS.
	std::array<RayTracingStaticDraw, 2> draws{
		RayTracingStaticDraw{ 1, 2, math::Matrix4x4::identity(), 0, 4 },
		RayTracingStaticDraw{ 3, 4, math::Matrix4x4::identity(), 6, 4 }
	};
	std::vector<math::Vector3> vertices;
	for (bool coincident : { false, true })
	{
		vertices.clear();
		for (uint32_t i = 0; i < 10; ++i)
		{
			const float x = coincident ? 0.0f : (i % 2 == 0 ? -10.0f : 10.0f);
			vertices.push_back({ x, 0.0f, 0.0f });
			vertices.push_back({ x, 1.0f, 0.0f });
			vertices.push_back({ x, 0.0f, 1.0f });
		}

		auto partition = RayTracingPartition::build(draws, vertices, 4);
		if (partition.clusters.size() != 2 || partition.primitive_ids.size() != 8)
		{
			throw std::runtime_error("Unexpected static partition size");
		}
		uint32_t offset = 0;
		for (const auto& cluster : partition.clusters)
		{
			if (cluster.first_primitive != offset || cluster.primitive_count != 4)
			{
				throw std::runtime_error("Invalid static cluster range");
			}
			for (uint32_t i = 0; i < cluster.primitive_count; ++i)
			{
				if (!coincident && partition.primitive_ids[offset + i] % 2 != partition.primitive_ids[offset] % 2)
				{
					throw std::runtime_error("Static partition mixed separated triangle groups");
				}
			}
			offset += cluster.primitive_count;
		}
		std::ranges::sort(partition.primitive_ids);
		if (partition.primitive_ids != std::vector<uint32_t>{ 0, 1, 2, 3, 6, 7, 8, 9 })
		{
			throw std::runtime_error("Static partition lost source primitive IDs");
		}
	}

	if (RayTracingPartition::build(draws, vertices, 8).clusters.size() != 1 ||
		!RayTracingPartition::build(draws, vertices, 0).clusters.empty())
	{
		throw std::runtime_error("Incorrect static cluster capacity handling");
	}
	for (uint32_t first : { 3u, 7u })
	{
		draws[1].first_triangle = first;
		if (!RayTracingPartition::build(draws, vertices, 4).clusters.empty())
		{
			throw std::runtime_error("Accepted overlapping or out-of-range static triangles");
		}
	}
	std::puts("Static ray tracing partition checks passed.");
}

void checkSharedSceneLimits(const IBvhOptimization& tracer)
{
	const auto layout = tracer.getSharedBLASLayout(1, 1);
	if (!layout || layout->alignment != 256 || layout->stride != 64)
	{
		throw std::runtime_error("Unexpected Radeon Rays shared BLAS buffer layout");
	}
	// A shared wide address has 30 bits for the instance, BLAS-local index and three count bits.
	if (!tracer.getSharedBLASLayout(256, 262145) || tracer.getSharedBLASLayout(257, 262145) ||
		!tracer.getSharedBLASLayout(257, 262144))
	{
		throw std::runtime_error("Shared BLAS address budget check failed");
	}
	if (tracer.getSharedBLASLayout(0, 1) || tracer.getSharedBLASLayout(1, 0) ||
		!tracer.getSharedBLASLayout(2048, 1) || tracer.getSharedBLASLayout(2049, 1))
	{
		throw std::runtime_error("Shared BLAS instance or triangle limit check failed");
	}
	std::puts("Shared BLAS address and instance limits passed.");
}

}  // namespace

int main()
try
{
	using namespace render;
	checkRayTracingGeometry();
	checkRayTracingPartition();

	Microsoft::WRL::ComPtr<ID3D12Debug1> debug;
	if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
	{
		debug->EnableDebugLayer();
		debug->SetEnableGPUBasedValidation(TRUE);
	}
	auto device = IRenderDevice::create<ERenderAPI::kD3D12>({});
	if (!device)
	{
		throw std::runtime_error("D3D12 device creation failed");
	}
	auto tracer = D3D12RadeonRays::create(*device);
	if (!tracer)
	{
		throw std::runtime_error("Radeon Rays runtime unavailable");
	}
	Microsoft::WRL::ComPtr<ID3D12InfoQueue> info;
	if (debug)
	{
		static_cast<D3D12RenderDevice&>(*device).getD3D12Device()->QueryInterface(IID_PPV_ARGS(&info));
	}
	std::puts(info ? "D3D12 GPU-based validation enabled." : "D3D12 GPU-based validation unavailable.");
	IRayTracing& backend = *tracer;
	auto* optimization = backend.getBvhOptimization();
	auto* scheduling = backend.getRayScheduling();
	if (!optimization || !scheduling)
	{
		throw std::runtime_error("Missing Radeon Rays build or scheduling interface");
	}
	scheduling->setSortingBounds(math::AABB({ -2, -2, 0 }, { 22, 22, 20 }));
	RadeonTestContext test{ *device, *tracer };
	const auto capabilities = test.tracer.getCapabilities();
	if (capabilities.hardware_accelerated || !capabilities.instancing)
	{
		throw std::runtime_error("Expected software tracing with instancing");
	}
	checkSharedSceneLimits(*optimization);
	checkIndexedDispatch(test);
	checkStackReuse(test);
	checkTraceBufferGrowth(test);
	for (uint32_t count : { 1u, 2u, 4u, 7u, 8u, 257u, 513u })
	{
		checkHierarchy(test, count);
	}
	// Many overlapping projected triangles exercise long pending-child stacks.
	checkHierarchy(test, 65537, true);
	// Quantization must also be conservative for bounds far from the world origin.
	checkHierarchy(test, 257, false, 1048576.0f);
	checkMergedLeafBounds(test);
	checkTreeletRestructure(test);
	checkConservativeBounds(test);
	checkPendingGroupsAndRemap(test);
	checkAlternateRoots(test);
	checkAlternateRoots(test, 1048576.0f);
	// A singleton BLAS compacts to a triangle-only arena.
	checkAlternateRoots(test, 0.0f, 1);
	tracer.reset();
	checkWideTransformUpdates(*device, false);
	checkWideTransformUpdates(*device, true);
	checkWideSurfaceUpdates(*device);
	checkEmptyScene(*device);
	size_t errors = 0;
	size_t warnings = 0;
	if (info)
	{
		for (uint64_t index = 0; index < info->GetNumStoredMessages(); ++index)
		{
			SIZE_T size = 0;
			if (FAILED(info->GetMessage(index, nullptr, &size)) || size == 0)
			{
				throw std::runtime_error("Unable to query D3D12 validation message size");
			}
			std::vector<std::byte> message(size);
			auto* data = reinterpret_cast<D3D12_MESSAGE*>(message.data());
			if (FAILED(info->GetMessage(index, data, &size)))
			{
				throw std::runtime_error("Unable to read D3D12 validation message");
			}
			if (data->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
			{
				const bool warning = data->Severity == D3D12_MESSAGE_SEVERITY_WARNING;
				warnings += warning;
				errors += !warning;
				std::fprintf(stderr, "D3D12 %s %u: %s\n", warning ? "warning" : "error", static_cast<uint32_t>(data->ID), data->pDescription);
			}
		}
		std::printf("D3D12 errors: %zu, warnings: %zu\n", errors, warnings);
	}
	return errors == 0 && warnings == 0 ? 0 : 1;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
