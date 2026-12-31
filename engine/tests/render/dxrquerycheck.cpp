#include "../../source/render/source/interface/d3d12/d3d12dxr.hpp"
#include "../../source/render/source/interface/d3d12/d3d12radeonrays.hpp"
#include "../../source/render/source/interface/d3d12/d3d12renderdevice.hpp"
#include "../../source/render/source/interface/raytracingselection.hpp"

#include "raytracing/raytracinggeometry.hpp"
#include "raytracing/raytracingscene.hpp"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/gpuresourcemanager.h>
#include <engine/render/interface/raytracing.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>


namespace {

using namespace render;
using Ray = RayTracingRay;
using Hit = RayTracingHit;
using Stage = ERayTraceStage;
using State = EResourceState;
using Usage = EBufferUsage;
constexpr Usage kStructuredUav = Usage::kStructured | Usage::kUnorderedAccess;
constexpr uint32_t kOffset = 3;
constexpr uint32_t kCount = 1027;
constexpr uint32_t kPrefix = 514;
constexpr uint32_t kSlots = kOffset + kCount + 64;
constexpr uint32_t kGuard = 0xababababu;
constexpr float kTolerance = 1e-5f;
constexpr uint32_t kPrimitives[] = { 71, 23, 45, 37, 19 };
constexpr const char* kAmbiguous[] = { "shared edge", "coplanar tie", "interval boundary" };
constexpr uint32_t kDiagnosticCount = std::size(kAmbiguous);

constexpr float kVertices[][3] = {
	{ 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 }, { 0, 0, 1 }, { 1, 0, 1 }, { 0, 1, 1 },
	{ 1.5f, 0, 0 }, { 2.5f, 0, 0 }, { 1.5f, 1, 0 }
};
constexpr uint32_t kIndices[] = { 0, 1, 2, 1, 3, 2, 4, 5, 6, 7, 8, 9, 7, 8, 9 };


math::Matrix4x4 mirroredWorld()
{
	math::Matrix4x4 mirror = math::Matrix4x4::identity();
	mirror.m00 = -1;
	mirror.m03 = 6;
	mirror.m11 = 2;
	return mirror;
}


void check(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}


struct Inputs
{
	std::array<Ray, kSlots> rays{};
	std::array<uint32_t, kPrefix> csm{};
	std::array<Hit, kCount> expected{};

	Inputs()
	{
		// The two layers are at t = 1 and t = 1.5 in either direction. A unit direction would change the clipped results.
		for (uint32_t lane = 0; lane < kCount - kDiagnosticCount; ++lane)
		{
			// Reserve the start of the second stage for diagnostics. Keep strict hits in the partial final group.
			const uint32_t slot = lane < kPrefix ? lane : lane + kDiagnosticCount;
			const bool mirror = (lane & 8) != 0;
			const bool reverse = (lane & 16) != 0;
			const uint32_t sample = lane % 8;
			const float x = sample == 2 ? 1.25f : 0.125f;
			float min_t = sample == 4 ? 1.25f : 0.01f;
			float max_t = sample == 0 ? 0.0f : sample == 1 ? -1.0f : sample == 3 ? 0.75f : 2.0f;
			// Bound the exact-endpoint diagnostic with strict intervals on either side of the first surface.
			if (lane & 32)
			{
				const float before = std::nextafter(1.0f, 0.0f);
				const float after = std::nextafter(1.0f, 2.0f);
				if (sample == 3) max_t = before;
				if (sample == 4) min_t = after;
				if (sample == 5) max_t = after;
				if (sample == 6) min_t = before;
			}
			rays[kOffset + slot] = { { mirror ? 6.0f - x : x, mirror ? 0.5f : 0.25f, reverse ? 3.0f : -2.0f },
				min_t, { 0, 0, reverse ? -2.0f : 2.0f }, max_t };
			if (lane < kPrefix) csm[lane] = lane % 32 == 0 ? 0u : 1u;
			Hit& hit = expected[slot];
			hit.instance = sample < 4 ? kRayTracingMiss : 0u;
			const uint32_t local = reverse != (sample == 4) ? 2u : 0u;
			hit.primitive = mirror ? kPrimitives[local] : 10 + local;
			hit.uv = { 0.125f, 0.25f };
			if (mirror) std::swap(hit.uv[0], hit.uv[1]);
		}
		rays[kOffset + kPrefix] = { { 0.5f, 0.5f, -2 }, 0.01f, { 0, 0, 2 }, 1.25f };
		rays[kOffset + kPrefix + 1] = { { 1.75f, 0.25f, -2 }, 0.01f, { 0, 0, 2 }, 2 };
		rays[kOffset + kPrefix + 2] = { { 0.125f, 0.25f, -2 }, 0.01f, { 0, 0, 2 }, 1 };
	}
};


struct TestContext
{
	IRenderDevice& device;
	IRayTracing& tracer;
	bool hardware;
	std::vector<UniqueBuffer> buffers;
	IBuffer* scene = nullptr;

	~TestContext()
	{
		device.waitForShutdown();
		if (scene) tracer.releaseScene(*scene);
	}

	IBuffer& allocate(size_t bytes, uint32_t stride, Usage usage)
	{
		auto buffer = device.getResourceManager().createUniqueBuffer({ bytes, 0, stride, usage });
		check(buffer != nullptr, "Buffer allocation failed");
		buffers.push_back(std::move(buffer));
		return *buffers.back();
	}

	ICommandList& begin(const char* label)
	{
		ICommandList* list = device.acquireCommandList(ECommandListType::kDirect, label);
		check(list != nullptr, label);
		return *list;
	}

	void submit(ICommandList& list, [[maybe_unused]] bool counters = false)
	{
		check(device.submitCommandList(list), "Direct submission failed");
#ifndef BOREAL_DEPLOY
		if (counters) tracer.finishStats();
#endif
		const QueueFence fence = device.executeCommandLists(ECommandListType::kDirect);
		check(fence.valid(), "Direct execution failed");
		tracer.recordSubmission(fence.value);
		check(device.waitForFence(fence), "Direct wait failed");
	}

	template<typename T, size_t N>
	IBuffer& upload(ICommandList& list, const T (&data)[N], Usage usage, State state)
	{
		IBuffer& buffer = allocate(sizeof(data), sizeof(T), usage);
		check(list.uploadBuffer(buffer, data, sizeof(data)), "Scene upload failed");
		list.requireBufferState(buffer, state);
		return buffer;
	}

	void build()
	{
		constexpr uint32_t kVertexCount = std::size(kVertices);
		constexpr uint32_t kTriangles = std::size(kIndices) / 3;
		constexpr RayTracingInstanceHitRemap remap[] = { { 10, kTriangles, 0 }, { 0, kTriangles, 1, 1 } };
		ICommandList& list = begin("Build query test scene");
		const State input = hardware ? State::kShaderResource : State::kUnorderedAccess;
		IBuffer& positions = upload(list, kVertices, kStructuredUav, input);
		IBuffer& triangles = upload(list, kIndices, kStructuredUav, input);
		IBuffer& map = upload(list, remap, Usage::kStructured, State::kCommon);
		IBuffer& primitives = upload(list, kPrimitives, Usage::kStructured, State::kCommon);
		size_t blas_bytes = 0, tlas_bytes = 0, blas_scratch = 0, tlas_scratch = 0;
		check(tracer.getBLASBuildSizes(positions, triangles, kVertexCount, kTriangles, blas_bytes, blas_scratch), "BLAS size query failed");
		check(tracer.getTLASBuildSizes(2, tlas_bytes, tlas_scratch), "TLAS size query failed");
		IBuffer& blas = allocate(blas_bytes, hardware ? 0 : 4, hardware ? Usage::kBottomLevelAS : Usage::kUnorderedAccess);
		scene = &allocate(tlas_bytes, hardware ? 0 : 4, hardware ? Usage::kTopLevelAS : Usage::kUnorderedAccess);
		IBuffer& scratch = allocate(std::max({ blas_scratch, tlas_scratch, size_t{ 256 } }), 4, Usage::kUnorderedAccess);
		if (!hardware)
		{
			list.requireBufferState(blas, State::kUnorderedAccess);
			list.requireBufferState(scratch, State::kUnorderedAccess);
		}
		check(tracer.buildBLAS(list, positions, triangles, kVertexCount, kTriangles, blas, scratch), "BLAS build failed");
		if (!hardware)
		{
			list.bufferUavBarrier(scratch);
			list.requireBufferState(blas, State::kShaderResource);
			list.requireBufferState(*scene, State::kUnorderedAccess);
		}
		const RayTracingInstance instances[] = { { &blas, math::Matrix4x4::identity(), kTriangles }, { &blas, mirroredWorld(), kTriangles } };
		check(tracer.buildTLAS(list, instances, *scene, scratch, map, &primitives), "TLAS build failed");
		if (!hardware) list.requireBufferState(*scene, State::kCommon);
		submit(list);
	}

	template<typename T>
	std::array<T, kSlots> trace(const Inputs& inputs)
	{
		constexpr bool kClosest = std::is_same_v<T, Hit>;
		std::array<T, kSlots> output;
		std::memset(output.data(), 0xab, sizeof(output));
		IBuffer& rays = allocate(sizeof(inputs.rays), sizeof(Ray), kStructuredUav);
		IBuffer& hits = allocate(sizeof(output), sizeof(T), kStructuredUav);
		IBuffer& readback = allocate(sizeof(output), 0, Usage::kCpuRead);
		IBuffer& ray_readback = allocate(sizeof(inputs.rays), 0, Usage::kCpuRead);
		ICommandList& list = begin(kClosest ? "Test closest hits" : "Test visibility");
		check(list.uploadBuffer(rays, inputs.rays.data(), sizeof(inputs.rays)), "Ray upload failed");
		check(list.uploadBuffer(hits, output.data(), sizeof(output)), "Guard upload failed");
		RayTraceBatch batch{ *scene, rays, hits, kCount, Stage::kGiBounce, kOffset, kCount - kPrefix, Stage::kSpecularBounce };
		if (!kClosest)
		{
			batch.csm_results = &allocate(sizeof(inputs.csm), sizeof(uint32_t), Usage::kStructured);
			check(list.uploadBuffer(*batch.csm_results, inputs.csm.data(), sizeof(inputs.csm)), "CSM upload failed");
			list.requireBufferState(*batch.csm_results, State::kCommon);
		}
		if (!hardware) list.requireBufferState(*scene, State::kUnorderedAccess);
		list.requireBufferState(rays, State::kUnorderedAccess);
		list.requireBufferState(hits, State::kUnorderedAccess);
		const auto issue = [&](const RayTraceBatch& query)
		{
			return kClosest ? tracer.traceClosestHit(list, query) : tracer.traceAnyHit(list, query);
		};
		RayTraceBatch invalid = batch;
		invalid.first_ray = kSlots - kCount + 1;
		check(!issue(invalid), "Accepted out-of-range query");
		invalid.first_ray = kOffset;
		invalid.second_ray_count = kCount;
		check(!issue(invalid), "Accepted invalid stage split");
		invalid.ray_count = invalid.second_ray_count = 0;
		check(!issue(invalid), "Accepted empty query");
#ifndef BOREAL_DEPLOY
		const uint64_t frame = kClosest ? 3 : 1;
		tracer.beginStats(true, frame);
#endif
		check(issue(batch), "Query failed");
		list.requireBufferState(hits, State::kCopySrc);
		list.copyBufferToReadback(hits, readback, sizeof(output));
		list.requireBufferState(rays, State::kCopySrc);
		list.copyBufferToReadback(rays, ray_readback, sizeof(inputs.rays));
		submit(list, true);
		check(readback.read(output.data(), sizeof(output)), "Hit readback failed");
		std::array<Ray, kSlots> after;
		check(ray_readback.read(after.data(), sizeof(after)), "Ray readback failed");
		check(std::memcmp(after.data(), inputs.rays.data(), sizeof(after)) == 0, "Query modified ray data");
		RayTraceStats expected{};
		for (uint32_t i = 0; i < kSlots; ++i)
		{
			if (i < kOffset || i >= kOffset + kCount)
			{
				const auto* bytes = reinterpret_cast<const unsigned char*>(&output[i]);
				check(std::all_of(bytes, bytes + sizeof(T), [](unsigned char b) { return b == 0xab; }), "Overwrote a guard");
				continue;
			}
			uint32_t instance;
			if constexpr (kClosest) instance = output[i].instance;
			else instance = output[i];
			check(instance != kGuard, "Unwritten hit");
			check(instance < 2 || instance == kRayTracingMiss, "Invalid instance index");
			const uint32_t lane = i - kOffset;
			const bool prefix = lane < kPrefix;
			auto& counts = expected.stages[static_cast<size_t>(prefix ? batch.stage : batch.second_stage)];
			++counts.submitted;
			counts.valid += inputs.rays[i].max_t > 0;
			counts.hits += instance != kRayTracingMiss;
			counts.csm_resolved += batch.csm_results && prefix && inputs.csm[lane] == 0;
		}
#ifndef BOREAL_DEPLOY
		tracer.beginStats(true, frame + 1);
		const auto& measured = tracer.getStats();
		check(measured && measured->frame == frame, "Missing ray counters");
		for (size_t i = 0; i < expected.stages.size(); ++i)
		{
			const auto& a = expected.stages[i];
			const auto& b = measured->stages[i];
			check(a.submitted == b.submitted && a.valid == b.valid && a.hits == b.hits && a.csm_resolved == b.csm_resolved, "Stage counters differ");
		}
		tracer.finishStats();
#endif
		return output;
	}
};


bool matches(const Hit& a, const Hit& b)
{
	return a.instance == b.instance && (a.instance == kRayTracingMiss ||
		(a.primitive == b.primitive && std::abs(a.uv[0] - b.uv[0]) <= kTolerance && std::abs(a.uv[1] - b.uv[1]) <= kTolerance));
}


// The fixture has parallel XY triangles. Intersect their world-space planes directly, including the mirrored winding.
void checkReference(const Inputs& inputs)
{
	uint32_t hits = 0;
	for (uint32_t lane = 0; lane < kCount; ++lane)
	{
		if (lane >= kPrefix && lane < kPrefix + kDiagnosticCount) continue;
		const Ray& ray = inputs.rays[lane + kOffset];
		Hit actual{ {}, kRayTracingMiss, 0 };
		float closest = ray.max_t;
		for (uint32_t instance = 0; instance < 2; ++instance)
		{
			const auto world = instance ? mirroredWorld() : math::Matrix4x4::identity();
			const auto point = [&](uint32_t index)
			{
				const auto& p = kVertices[kIndices[index]];
				return std::array{ world.m00 * p[0] + world.m03, world.m11 * p[1], p[2] };
			};
			for (uint32_t i = 0; i < std::size(kIndices); i += 3)
			{
				const auto a = point(i);
				const float t = (a[2] - ray.origin[2]) / ray.direction[2];
				if (t < ray.min_t || t > closest) continue;
				const auto b = point(i + (instance ? 2 : 1));
				const auto c = point(i + (instance ? 1 : 2));
				const float x = ray.origin[0] - a[0], y = ray.origin[1] - a[1];
				const float det = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]);
				const float u = (x * (c[1] - a[1]) - y * (c[0] - a[0])) / det;
				const float v = (y * (b[0] - a[0]) - x * (b[1] - a[1])) / det;
				if (u < 0 || v < 0 || u + v > 1) continue;
				closest = t;
				actual = { { u, v }, 0, instance ? kPrimitives[i / 3] : 10 + i / 3 };
			}
		}
		check(matches(actual, inputs.expected[lane]), "Invalid CPU reference for the query fixture");
		hits += actual.instance != kRayTracingMiss;
	}
	std::printf("PASS CPU reference: %u strict rays, %u hits, %u misses, %u diagnostic rays\n",
		kCount - kDiagnosticCount, hits, kCount - kDiagnosticCount - hits, kDiagnosticCount);
}


void checkSceneMotion(D3D12RenderDevice& device)
{
	RayTracingSelection selection{ ERayTracingRequest::kDxr };
	auto scene = RayTracingScene::create(device, &selection);
	check(scene && selection.active == ERayTracingBackend::kDxr, "Strict DXR selection failed");
	check(!scene->tracer().getBvhOptimization() && !scene->tracer().getRayScheduling(), "DXR exposed software-only options");
	TestContext test{ device, scene->tracer(), true };
	auto white = device.getResourceManager().createUniqueTexture({ 1, 1, 1, 1, ETextureFormat::kRGBA8_Unorm });
	check(white != nullptr, "White texture allocation failed");
	asset::LoadedMeshData source;
	source.vertices.resize(3);
	source.vertices[1].position[0] = 1;
	source.vertices[2].position[1] = 1;
	for (auto& vertex : source.vertices) vertex.position[2] = 1;
	source.indices = { 0, 1, 2 };
	RenderMesh mesh{};
	mesh.source_geometry = &source;
	mesh.bounds_center = { 0.5f, 0.5f, 1 };
	mesh.bounds_half_extents = { 0.5f, 0.5f, 0 };
	mesh.vertex_stride = sizeof(asset::LoadedMeshData::Vertex);
	mesh.index_count = 3;
	IBuffer& vb = test.allocate(3 * mesh.vertex_stride, 0, Usage::kVertex);
	IBuffer& ib = test.allocate(3 * sizeof(uint32_t), 0, Usage::kIndex);
	mesh.vertex_buffer = &vb;
	mesh.index_buffer = &ib;
	mesh.material.metallic_factor = 0.25f;
	mesh.material.roughness_factor = 0.75f;
	ICommandList& upload = test.begin("DXR scene fixture");
	const uint32_t texel = 0xffffffffu;
	check(white->uploadPixels(&texel, sizeof(texel), &upload) &&
		upload.uploadBuffer(vb, source.vertices.data(), vb.getDesc().size) &&
		upload.uploadBuffer(ib, source.indices.data(), ib.getDesc().size), "Scene input upload failed");
	test.submit(upload);

	const auto identity = math::Matrix4x4::identity();
	StaticMeshDraw draws[] = { { mesh, identity, {} }, { mesh, mirroredWorld(), {} } };
	draws[1].mirrored = true;
	constexpr auto lod = ERayTracingGeometryLod::kHigh;
	const auto submit = [&](bool wait)
	{
		const auto fence = device.executeCommandLists(ECommandListType::kDirect);
		check(fence.valid(), "Scene submission failed");
		scene->recordSubmission(fence.value);
		if (wait) check(device.waitForFence(fence), "Scene submission wait failed");
	};
	check(scene->prepare({ draws, 1 }, 1, lod, nullptr, 1), "Static singleton build failed");
	const auto singleton = scene->geometry();
	check(singleton.bvh && singleton.vertex_count == 3 && !singleton.vertices, "Incorrect sky-only singleton geometry");
#ifndef BOREAL_DEPLOY
	const auto single = scene->getBvhStats();
	check(single && single->blas_count == 1 && single->instance_count == 1 && single->native_blas_memory.buffer_bytes &&
		single->native_tlas_memory.buffer_bytes && !single->binary_nodes, "Incorrect native singleton statistics");
#endif
	draws[0].world.m03 = 3;
	check(scene->prepare({ draws, 1 }, 2, lod, white.get(), 1), "Simultaneous refit and late upload failed");
	const auto shaded = scene->geometry();
	check(shaded.bvh == singleton.bvh && shaded.vertices && shaded.materials && shaded.version == singleton.version + 1 &&
		shaded.history_version == singleton.history_version, "First material upload during motion replaced the BLAS or TLAS");
	draws[0].world = identity;

	// Replace one scene before submission and add shading data after the next sky-only build.
	check(scene->prepare(draws, 2, lod, nullptr, 2), "Two-instance build failed");
	const auto sky = scene->geometry();
	check(sky.bvh && sky.vertex_count == 6 && !sky.vertices, "Incorrect sky-only pair geometry");
#ifndef BOREAL_DEPLOY
	const auto pair = scene->getBvhStats();
	check(pair && pair->blas_count == 1 && pair->instance_count == 2, "Shared BLAS was duplicated");
#endif
	check(scene->prepare(draws, 2, lod, white.get(), 2), "Late surface upload failed");
	const auto before = scene->geometry();
	check(before.bvh == sky.bvh && before.version == sky.version && before.vertices && before.materials, "Late upload replaced the TLAS");
	submit(false);

	auto& world = draws[1].world;
	world.m00 = world.m11 = 0;
	world.m01 = -3;
	world.m10 = -2;
	world.m22 = 4;
	world.m03 = 7;
	world.m13 = -4;
	world.m23 = 1;
	scene->setBvhMode(ERayTracingBvhMode::kSpatialSharedWide, kDefaultRayTracingClusterTriangles, 1);
	check(scene->prepare(draws, 3, lod, nullptr, 2), "DXR refit failed");
	submit(true);
	const auto moved = scene->geometry();
	check(moved.bvh == before.bvh && moved.vertices == before.vertices && moved.materials == before.materials &&
		moved.version == before.version + 1 && moved.history_version == before.history_version, "Refit replaced the hierarchy or reset history");
	check(scene->prepare(draws, 4, lod, white.get(), 2) && scene->geometry().version == moved.version, "Unchanged transforms caused a refit");

	const auto verify = [&]()
	{
		const auto& geometry = scene->geometry();
		ICommandList& list = test.begin("Verify DXR scene motion");
		const Ray rays[] = {
			{ { 0.125f, 0.25f, 0 }, 0, { 0, 0, 1 }, 10 },
			{ { 6.25f, -4.25f, 0 }, 0, { 0, 0, 1 }, 10 },
			{ { 5.875f, 0.5f, 0 }, 0, { 0, 0, 1 }, 10 }
		};
		IBuffer& input = test.upload(list, rays, kStructuredUav, State::kUnorderedAccess);
		IBuffer& hits = test.allocate(std::size(rays) * sizeof(Hit), sizeof(Hit), kStructuredUav);
		list.requireBufferState(hits, State::kUnorderedAccess);
		check(scene->tracer().traceClosestHit(list, { *geometry.bvh, input, hits, std::size(rays), Stage::kGiPrimary }),
			"Scene query failed");
		const auto copy = [&](IBuffer& buffer) -> IBuffer&
		{
			IBuffer& result = test.allocate(buffer.getDesc().size, 0, Usage::kCpuRead);
			list.requireBufferState(buffer, State::kCopySrc);
			list.copyBufferToReadback(buffer, result, buffer.getDesc().size);
			list.requireBufferState(buffer, State::kCommon);
			return result;
		};
		IBuffer& hit_copy = copy(hits);
		IBuffer& vertex_copy = copy(*geometry.vertices);
		IBuffer& material_copy = copy(*geometry.materials);
		check(device.submitCommandList(list), "Scene readback submission failed");
		submit(true);
		Hit actual[std::size(rays)]{};
		check(hit_copy.read(actual, sizeof(actual)) && matches(actual[0], { { 0.125f, 0.25f }, 0, 0 }) &&
			matches(actual[1], { { 0.25f, 0.125f }, 0, 1 }) && actual[2].instance == kRayTracingMiss, "Incorrect moved hit or UV");
		const auto expected = RayTracingGeometry::build(draws, { lod, white.get(), true, true, true, true }, {});
		check(expected.has_value(), "CPU geometry reference failed");
		std::array<math::Vector3, 6> vertices;
		std::array<RayTracingMaterials::SurfaceMaterial, 2> materials;
		check(expected->vertices.size() == vertices.size() && vertex_copy.read(vertices.data(), sizeof(vertices)) &&
			std::equal(vertices.begin(), vertices.end(), expected->vertices.begin()), "Stale surface positions");
		check(expected->surfaces.materials.size() == materials.size() && material_copy.read(materials.data(), sizeof(materials)),
			"Surface material readback failed");
		for (size_t i = 0; i < materials.size(); ++i)
		{
			const auto& a = materials[i];
			const auto& b = expected->surfaces.materials[i];
			check(a.normal_x == b.normal_x && a.normal_y == b.normal_y && a.normal_z == b.normal_z &&
				a.tangent_x == b.tangent_x && a.tangent_y == b.tangent_y && a.tangent_z == b.tangent_z &&
				a.world_sign == b.world_sign && a.metallic_factor == b.metallic_factor && a.roughness_factor == b.roughness_factor,
				"Stale normal axes, tangents or material");
		}
	};
	verify();
	check(scene->prepare(draws, 5, lod, white.get(), 3) && scene->geometry().history_version != moved.history_version,
		"Replacement failed to invalidate history");
	submit(true);
	verify();
	draws[1].mirrored = false;
	world.m10 = 2;
	const auto history = scene->geometry().history_version;
	check(scene->prepare(draws, 6, lod, white.get(), 3) && scene->geometry().history_version != history, "Winding change reused the old mapping");
	// Force preparation to fail before recording. Retire the obsolete snapshot and retry the same revision.
	draws[0].world.m00 = 0;
	const auto cleared = [&]
	{
		const auto& geometry = scene->geometry();
#ifndef BOREAL_DEPLOY
		if (scene->getBvhStats()) return false;
#endif
		return !geometry.bvh && !geometry.vertex_count && !geometry.vertices && !geometry.triangles &&
			!geometry.materials && !geometry.surface_vertices && geometry.textures.empty();
	};
	check(!scene->prepare(draws, 7, lod, nullptr, 4) && cleared(), "Failed replacement retained the previous scene");
	draws[0].world = identity;
	check(scene->prepare(draws, 7, lod, nullptr, 4) && scene->geometry().bvh, "Failed replacement suppressed a retry");
	check(!scene->prepare({}, 8, lod, nullptr, 5) && cleared(), "Empty scene retained its hierarchy");
	submit(true);
	std::puts("PASS DXR scene motion, late surface upload, replacement and empty scene");
}


void compare(D3D12RenderDevice& device, const Inputs& inputs)
{
	auto software = D3D12RadeonRays::create(device);
	check(software != nullptr, "Radeon Rays initialization failed");
	std::string failure;
	auto dxr = D3D12Dxr::create(device, failure);
	check(dxr != nullptr, failure.c_str());
	check(!software->getCapabilities().hardware_accelerated && dxr->getCapabilities().hardware_accelerated, "Incorrect backend");
	TestContext reference{ device, *software, false };
	TestContext native{ device, *dxr, true };
	reference.build();
	native.build();
	const auto any = reference.trace<uint32_t>(inputs);
	const auto dxr_any = native.trace<uint32_t>(inputs);
	const auto closest = reference.trace<Hit>(inputs);
	const auto dxr_closest = native.trace<Hit>(inputs);
	for (uint32_t lane = 0; lane < kCount; ++lane)
	{
		const uint32_t i = lane + kOffset;
		const bool blocked = any[i] != kRayTracingMiss;
		const bool dxr_blocked = dxr_any[i] != kRayTracingMiss;
		const Hit& a = closest[i];
		const Hit& b = dxr_closest[i];
		if (lane >= kPrefix && lane < kPrefix + kDiagnosticCount)
		{
			std::printf("%s (blocked/primitive): software %d/%u, DXR %d/%u\n", kAmbiguous[lane - kPrefix],
				blocked, a.instance == kRayTracingMiss ? kRayTracingMiss : a.primitive,
				dxr_blocked, b.instance == kRayTracingMiss ? kRayTracingMiss : b.primitive);
			continue;
		}
		const Hit& expected = inputs.expected[lane];
		if (blocked != dxr_blocked || blocked != (expected.instance != kRayTracingMiss) ||
			!matches(a, b) || !matches(expected, a) || !matches(expected, b))
		{
			std::fprintf(stderr, "Ray %u: software blocked %d, DXR blocked %d\n", i, blocked, dxr_blocked);
			const auto print = [](const char* name, const Hit& hit)
			{
				if (hit.instance == kRayTracingMiss) std::fprintf(stderr, "%s miss\n", name);
				else std::fprintf(stderr, "%s %u/%u uv (%g, %g)\n", name, hit.instance, hit.primitive, hit.uv[0], hit.uv[1]);
			};
			print("Expected", expected);
			print("Software", a);
			print("DXR", b);
			throw std::runtime_error("Visibility, closest hit or barycentrics differ");
		}
	}
}

}  // namespace


int main(int argc, char** argv)
try
{
	using namespace render;
	const Inputs inputs;
	checkReference(inputs);
	if (argc == 1) return 0;
	check(argc == 2 && std::strcmp(argv[1], "--gpu") == 0, "Usage: dxrquerycheck [--gpu]");
	Microsoft::WRL::ComPtr<ID3D12Debug1> debug;
	check(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))), "GPU-based validation unavailable");
	debug->EnableDebugLayer();
	debug->SetEnableGPUBasedValidation(TRUE);
	auto device = IRenderDevice::create<ERenderAPI::kD3D12>({ .enable_debug_validation_layer = true });
	check(device != nullptr, "D3D12 initialization failed");
	if (const char* reason = dxrSupportFailure(device->getInfo().ray_tracing); *reason)
	{
		std::printf("SKIP DXR query comparison: %s\n", reason);
		return 0;
	}
	auto& native = static_cast<D3D12RenderDevice&>(*device);
	Microsoft::WRL::ComPtr<ID3D12InfoQueue> info;
	check(SUCCEEDED(native.getD3D12Device()->QueryInterface(IID_PPV_ARGS(&info))), "D3D12 validation unavailable");
	compare(native, inputs);
	checkSceneMotion(native);
	for (uint64_t i = 0; i < info->GetNumStoredMessages(); ++i)
	{
		SIZE_T bytes = 0;
		check(SUCCEEDED(info->GetMessage(i, nullptr, &bytes)) && bytes, "Cannot size validation message");
		std::vector<std::byte> storage(bytes);
		auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
		check(SUCCEEDED(info->GetMessage(i, message, &bytes)), "Cannot read validation message");
		check(message->Severity > D3D12_MESSAGE_SEVERITY_WARNING, message->pDescription);
	}
	check(!info->GetNumMessagesDiscardedByMessageCountLimit(), "Discarded D3D12 validation messages");
	std::puts("PASS DXR and Radeon Rays query parity");
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
