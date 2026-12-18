#include "../../source/render/source/interface/d3d12/d3d12radeonrays.hpp"
#include "../../source/render/source/interface/d3d12/d3d12renderdevice.hpp"

#include <engine/math/aabb.h>
#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/gpuresourcemanager.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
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

struct Ray
{
	std::array<float, 3> origin;
	float min_t;
	std::array<float, 3> direction;
	float max_t;
};

struct Hit
{
	std::array<float, 2> uv;
	uint32_t instance;
	uint32_t primitive;
};

static_assert(sizeof(Ray) == 32 && sizeof(Hit) == 16);

struct TestContext
{
	IRenderDevice& device;
	D3D12RadeonRays& tracer;

	IBuffer& allocate(size_t size, uint32_t stride, EBufferUsage usage)
	{
		IBuffer* buffer = device.getResourceManager().createBuffer({ size, 0, stride, usage });
		if (!buffer)
		{
			throw std::runtime_error("GPU buffer allocation failed");
		}
		return *buffer;
	}

	void flush(ICommandList& commands)
	{
		device.submitCommandList(commands);
		const FenceValue fence = device.executeCommandLists(ECommandListType::kDirect);
		tracer.recordSubmission(fence);
		device.waitForDirectQueue(fence);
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
	std::vector<T> trace(IBuffer& geometry, IBuffer& rays, ERayCompactionMode compaction, ERaySortingMode sorting)
	{
		constexpr bool closest = std::is_same_v<T, Hit>;
		tracer.setCompactionMode(compaction, false);
		tracer.setSortingMode(sorting);
		std::vector<T> result(kRayCount + kRayOffset);
		const size_t bytes = result.size() * sizeof(T);
		IBuffer& hits = allocate(bytes, sizeof(T), kStructuredUav);
		IBuffer& readback = allocate(bytes, 0, EBufferUsage::kCpuRead);
		ICommandList& commands = device.acquireCommandList(ECommandListType::kDirect, "Wide BVH check trace");
		for (IBuffer* buffer : { &geometry, &rays, &hits })
		{
			commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
		}
		const auto stage = closest ? ERayTraceStage::kGiPrimary : ERayTraceStage::kGiSun;
		if (!tracer.trace(commands, geometry, rays, hits, kRayCount, closest, stage, 0, kRayOffset))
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

void compareClosest(const std::vector<Hit>& expected, const std::vector<Hit>& actual)
{
	for (uint32_t i = kRayOffset; i < expected.size(); ++i)
	{
		const Hit& a = expected[i];
		const Hit& b = actual[i];
		if (a.instance != b.instance || (a.instance != kMiss &&
			(a.primitive != b.primitive || std::abs(a.uv[0] - b.uv[0]) > 1e-5f || std::abs(a.uv[1] - b.uv[1]) > 1e-5f)))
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

void checkHierarchy(TestContext& test, uint32_t triangle_count, bool overlapping = false, float world_offset = 0.0f)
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
	std::vector<uint32_t> indices(positions.size());
	std::iota(indices.begin(), indices.end(), 0u);
	IBuffer& vertices = test.allocate(positions.size() * sizeof(positions[0]), sizeof(positions[0]), kStructuredUav);
	IBuffer& index_buffer = test.allocate(indices.size() * sizeof(uint32_t), sizeof(uint32_t), kStructuredUav);
	size_t result_size = 0;
	size_t scratch_size = 0;
	if (!test.tracer.getBuildSizes(vertices, index_buffer, triangle_count * 3, triangle_count, result_size, scratch_size))
	{
		throw std::runtime_error("BVH size query failed");
	}
	IBuffer& geometry = test.allocate(result_size, sizeof(uint32_t), EBufferUsage::kUnorderedAccess);
	IBuffer& scratch = test.allocate(scratch_size, sizeof(uint32_t), EBufferUsage::kUnorderedAccess);
	ICommandList& build = test.device.acquireCommandList(ECommandListType::kDirect, "Build check geometry");
	test.upload(build, vertices, positions, State::kUnorderedAccess);
	test.upload(build, index_buffer, indices, State::kUnorderedAccess);
	build.transitionBuffer(geometry, State::kCommon, State::kUnorderedAccess);
	build.transitionBuffer(scratch, State::kCommon, State::kUnorderedAccess);
	if (!test.tracer.build(build, vertices, index_buffer, triangle_count * 3, triangle_count, geometry, scratch))
	{
		throw std::runtime_error("Binary BVH build failed");
	}
	build.transitionBuffer(geometry, State::kUnorderedAccess, State::kCommon);
	test.flush(build);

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
	}
	IBuffer& ray_buffer = test.allocate(rays.size() * sizeof(Ray), sizeof(Ray), kStructuredUav);
	ICommandList& upload = test.device.acquireCommandList(ECommandListType::kDirect, "Upload check rays");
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
	struct WideMode
	{
		uint32_t width;
		bool compressed;
	};
	const WideMode modes[] = { { 4, false }, { 8, false }, { 4, true } };
	for (const WideMode mode : modes)
	{
		ICommandList& convert = test.device.acquireCommandList(ECommandListType::kDirect, "Convert check BVH");
		convert.transitionBuffer(geometry, State::kCommon, State::kUnorderedAccess);
		if (!test.tracer.buildWideBvh(convert, geometry, triangle_count, mode.width, mode.compressed))
		{
			throw std::runtime_error("Wide conversion failed");
		}
		convert.transitionBuffer(geometry, State::kUnorderedAccess, State::kCommon);
		test.flush(convert);
		for (bool prune : { false, true })
		{
			if (prune && !mode.compressed)
			{
				continue;
			}
			test.tracer.setPruneWidePending(prune);
			for (auto compaction : { Compaction::kDisabled, Compaction::kAll })
			{
				const auto sorting = compaction == Compaction::kAll ? Sorting::kDirection : Sorting::kDisabled;
				compareClosest(expected_closest, test.trace<Hit>(geometry, ray_buffer, compaction, sorting));
				compareAny(expected_any, test.trace<uint32_t>(geometry, ray_buffer, compaction, Sorting::kDisabled));
			}
			std::printf("%sBVH%u passed %u triangles (direct and compacted/sorted rays, pruning %s).\n",
				mode.compressed ? "Compressed " : "", mode.width, triangle_count, prune ? "on" : "off");
		}
		test.tracer.setPruneWidePending(false);
		test.tracer.releaseScene(geometry);
	}
	compareClosest(expected_closest, test.trace<Hit>(geometry, ray_buffer, Compaction::kDisabled, Sorting::kDisabled));
}

}  // namespace

int main()
try
{
	using namespace render;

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
	tracer->setSortingBounds(math::AABB({ -2, -2, 0 }, { 22, 22, 20 }));
	TestContext test{ *device, *tracer };
	for (uint32_t count : { 1u, 2u, 7u, 257u, 513u })
	{
		checkHierarchy(test, count);
	}
	// Many overlapping projected triangles exercise long pending-child stacks.
	checkHierarchy(test, 65537, true);
	// Quantization must also be conservative for bounds far from the world origin.
	checkHierarchy(test, 257, false, 1048576.0f);
	tracer.reset();
	size_t errors = 0;
	if (info)
	{
		for (uint64_t index = 0; index < info->GetNumStoredMessages(); ++index)
		{
			SIZE_T size = 0;
			if (FAILED(info->GetMessage(index, nullptr, &size)) || size == 0)
			{
				continue;
			}
			std::vector<std::byte> message(size);
			auto* data = reinterpret_cast<D3D12_MESSAGE*>(message.data());
			if (SUCCEEDED(info->GetMessage(index, data, &size)) && data->Severity < D3D12_MESSAGE_SEVERITY_WARNING)
			{
				++errors;
				std::fprintf(stderr, "D3D12 %u: %s\n", data->ID, data->pDescription);
			}
		}
	}
	std::printf("D3D12 errors: %zu\n", errors);
	return errors == 0 ? 0 : 1;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
