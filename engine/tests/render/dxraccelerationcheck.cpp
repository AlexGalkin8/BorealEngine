#include "../../source/render/source/interface/d3d12/d3d12dxracceleration.hpp"
#include "../../source/render/source/interface/d3d12/d3d12buffer.hpp"
#include "../../source/render/source/interface/d3d12/d3d12commandlist.hpp"
#include "../../source/render/source/interface/d3d12/d3d12renderdevice.hpp"
#include "../../source/render/source/interface/raytracingselection.hpp"

#include <engine/render/interface/gpuresourcemanager.h>
#include <engine/render/interface/raytracing.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>


namespace {

using namespace render;
constexpr size_t kAlignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
constexpr uint32_t kInstanceCount = 2;
using Instances = std::array<RayTracingInstance, kInstanceCount>;

struct DecodedScene
{
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_TOOLS_VISUALIZATION_HEADER header;
	D3D12_RAYTRACING_INSTANCE_DESC instances[kInstanceCount];
};
static_assert(sizeof(DecodedScene) == 8 + kInstanceCount * 64 && sizeof(DecodedScene) <= kAlignment);


void check(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}


struct TestContext
{
	D3D12RenderDevice& device;
	std::vector<UniqueBuffer> buffers;
	D3D12DxrAcceleration acceleration;

	explicit TestContext(D3D12RenderDevice& device) : device(device), acceleration(device) {}
	~TestContext() { device.waitForShutdown(); }

	D3D12Buffer& allocate(size_t size, uint32_t stride, EBufferUsage usage)
	{
		auto buffer = device.getResourceManager().createUniqueBuffer({ size, 0, stride, usage }, EGpuMemoryGroup::kBVH);
		check(buffer != nullptr, "GPU buffer allocation failed");
		buffers.push_back(std::move(buffer));
		return static_cast<D3D12Buffer&>(*buffers.back());
	}

	D3D12CommandList& begin(const char* name)
	{
		auto* commands = device.acquireCommandList(ECommandListType::kDirect, name);
		check(commands != nullptr, name);
		return static_cast<D3D12CommandList&>(*commands);
	}

	QueueFence submit(ICommandList& commands)
	{
		check(device.submitCommandList(commands), "DXR command list submission failed");
		const auto fence = device.executeCommandLists(ECommandListType::kDirect);
		check(fence.valid(), "DXR command list execution failed");
		acceleration.recordSubmission(fence.value);
		return fence;
	}

	IBuffer& decode(D3D12CommandList& commands, const IBuffer& scene)
	{
		// For a TLAS, the visualization payload is the header followed by the original instance descriptions in build order.
		auto& output = allocate(kAlignment, 4, EBufferUsage::kUnorderedAccess);
		auto& readback = allocate(sizeof(DecodedScene), 0, EBufferUsage::kCpuRead);
		commands.trackAccelerationStructure(scene);
		commands.requireBufferState(output, EResourceState::kUnorderedAccess);
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> list;
		check(SUCCEEDED(commands.getD3D12CommandList()->QueryInterface(IID_PPV_ARGS(&list))), "DXR command list unavailable");
		list->CopyRaytracingAccelerationStructure(getBufferGpuAddress(output), getBufferGpuAddress(scene),
			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_VISUALIZATION_DECODE_FOR_TOOLS);
		commands.requireBufferState(output, EResourceState::kCopySrc);
		commands.copyBufferToReadback(output, readback, sizeof(DecodedScene));
		return readback;
	}
};


void checkScene(const IBuffer& readback, const Instances& expected)
{
	DecodedScene decoded{};
	check(readback.read(&decoded, sizeof(decoded)), "TLAS readback failed");
	check(decoded.header.Type == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL && decoded.header.NumDescs == kInstanceCount,
		"Unexpected TLAS visualization header");
	for (uint32_t i = 0; i < kInstanceCount; ++i)
	{
		const auto& instance = decoded.instances[i];
		const auto& source = expected[i];
		check(instance.InstanceID == i && instance.InstanceMask == 0xff, "Incorrect TLAS instance ID or mask");
		check(instance.AccelerationStructure == getBufferGpuAddress(*source.geometry) + source.geometry_offset, "Incorrect BLAS address");
		for (uint32_t row = 0; row < 3; ++row)
		{
			for (uint32_t col = 0; col < 4; ++col)
			{
				check(std::abs(instance.Transform[row][col] - source.world[row][col]) < 1e-5f, "Incorrect TLAS instance transform");
			}
		}
	}
}


void checkBuildAndUpdate(D3D12RenderDevice& device)
{
	TestContext test(device);
	auto& acceleration = test.acceleration;
	constexpr float vertices[][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
	constexpr uint32_t indices[] = { 0, 1, 2 };
	auto& vertex_buffer = test.allocate(sizeof(vertices), sizeof(vertices[0]), EBufferUsage::kStructured);
	auto& index_buffer = test.allocate(sizeof(indices), sizeof(indices[0]), EBufferUsage::kStructured);
	size_t blas_size = 0, blas_scratch = 0, tlas_size = 0, tlas_scratch = 0;
	check(acceleration.getBLASBuildSizes(vertex_buffer, index_buffer, 3, 1, blas_size, blas_scratch), "BLAS size query failed");
	check(acceleration.getTLASBuildSizes(kInstanceCount, tlas_size, tlas_scratch), "TLAS size query failed");
	check(blas_size && tlas_size && blas_size % kAlignment == 0 && tlas_size % kAlignment == 0 &&
		blas_scratch % kAlignment == 0 && tlas_scratch % kAlignment == 0, "Invalid DXR prebuild sizes");
	auto& blas = test.allocate(blas_size + kAlignment, 0, EBufferUsage::kBottomLevelAS);
	auto& scene = test.allocate(tlas_size, 0, EBufferUsage::kTopLevelAS);
	auto& replacement = test.allocate(tlas_size, 0, EBufferUsage::kTopLevelAS);
	auto& scratch = test.allocate(std::max({ kAlignment, blas_scratch, tlas_scratch }), 4, EBufferUsage::kUnorderedAccess);
	check(!blas.hasSrv() && !blas.hasUav() && scene.hasSrv() && !scene.hasUav(), "Unexpected AS descriptors");

	const auto entries = device.getResourceManager().getGpuMemoryBreakdown();
	for (const auto* result : { &blas, &scene, &replacement })
	{
		const auto tracked = std::find_if(entries.begin(), entries.end(), [result](const auto& entry) { return entry.id == result->getID(); });
		check(tracked != entries.end() && tracked->group == EGpuMemoryGroup::kBVH && tracked->bytes >= result->getDesc().size,
			"Missing acceleration structure in GPU memory breakdown");
	}

	const auto identity = math::Matrix4x4::identity();
	auto mirrored = identity;
	mirrored.m00 = -1.0f;
	mirrored.m03 = 3.0f;
	mirrored.m11 = 2.0f;
	const Instances initial{ { { &blas, identity, 1, kAlignment }, { &blas, mirrored, 1, kAlignment } } };
	auto& build = test.begin("DXR indexed triangle");
	check(build.uploadBuffer(vertex_buffer, vertices, sizeof(vertices)) && build.uploadBuffer(index_buffer, indices, sizeof(indices)),
		"Triangle upload failed");
	check(!acceleration.buildBLAS(build, vertex_buffer, index_buffer, 3, 1, blas, scratch, 1), "Accepted unaligned BLAS offset");
	check(!acceleration.buildBLAS(build, vertex_buffer, index_buffer, 3, 1, blas, scratch, kAlignment * 2), "Accepted out-of-range BLAS");
	check(acceleration.buildBLAS(build, vertex_buffer, index_buffer, 3, 1, blas, scratch, kAlignment), "BLAS build failed");
	check(!acceleration.buildBLAS(build, vertex_buffer, index_buffer, 3, 1, blas, scratch, kAlignment), "Accepted overlapping BLAS");
	auto invalid = initial;
	invalid[0].geometry_offset = 0;
	check(!acceleration.buildTLAS(build, invalid, scene, scratch), "Accepted aligned but unbuilt BLAS");
	check(acceleration.buildTLAS(build, initial, scene, scratch), "TLAS build failed");
	auto& first = test.decode(build, scene);
	const auto built = test.submit(build);

	// Queue the update and the replacement without draining the previous submission.
	auto moved = initial;
	moved[0].world.m03 = -4.0f;
	moved[0].world.m13 = 1.5f;
	moved[0].world.m23 = 2.0f;
	// Drop a recorded scene before submission, then reuse the same TLAS storage for the real replacement below.
	{
		auto abandoned = D3D12CommandList::create(device, ECommandListType::kDirect);
		check(abandoned && abandoned->beginRecording(), "Cannot record abandoned build");
		check(acceleration.buildTLAS(*abandoned, initial, replacement, scratch), "Abandoned TLAS build failed");
		check(acceleration.updateTLAS(*abandoned, replacement, moved), "Abandoned TLAS update failed");
		check(abandoned->endRecording(), "Cannot close abandoned list");
	}
	acceleration.releaseScene(replacement);
	auto& update = test.begin("DXR transform update");
	check(!acceleration.updateTLAS(update, replacement, moved), "Abandoned TLAS is still registered");
	check(!acceleration.updateTLAS(update, scene, std::span(moved).first(1)), "Accepted an update with a different instance count");
	check(!acceleration.updateTLAS(update, scene, invalid), "Accepted changed BLAS offset");
	invalid = initial;
	invalid[0].world.m00 = 0.0f;
	check(!acceleration.updateTLAS(update, scene, invalid), "Accepted singular transform");
	check(acceleration.updateTLAS(update, scene, moved), "TLAS update failed");
	auto& second = test.decode(update, scene);
	const auto updated = test.submit(update);

	const Instances reordered{ moved[1], moved[0] };
	auto& replace = test.begin("DXR scene replacement");
	check(acceleration.buildTLAS(replace, reordered, replacement, scratch), "Replacement TLAS build failed");
	auto& third = test.decode(replace, replacement);
	const auto replaced = test.submit(replace);
	check(built.value < updated.value && updated.value < replaced.value, "Direct fence order is incorrect");
	check(device.waitForFence(updated), "TLAS update fence failed");
	const auto* update_scratch = acceleration.getUpdateScratch(scene);
	const uint64_t scratch_id = update_scratch ? update_scratch->getID() : 0;
	acceleration.releaseScene(scene);
	if (scratch_id)
	{
		const auto live = device.getResourceManager().getGpuMemoryBreakdown();
		check(std::none_of(live.begin(), live.end(), [scratch_id](const auto& entry) { return entry.id == scratch_id; }),
			"Retired TLAS scratch was retained by an unrelated submission");
	}
	check(device.waitForFence(replaced), "Replacement TLAS fence failed");
	acceleration.releaseScene(replacement);
	checkScene(first, initial);
	checkScene(second, moved);
	checkScene(third, reordered);
	std::printf("DXR BLAS %zu bytes, TLAS %zu bytes, scratch %zu bytes. Verified three GPU snapshots.\n",
		blas_size, tlas_size, scratch.getDesc().size);
}


void checkValidation(ID3D12InfoQueue& info)
{
	size_t issues = 0;
	for (uint64_t i = 0; i < info.GetNumStoredMessages(); ++i)
	{
		SIZE_T bytes = 0;
		check(SUCCEEDED(info.GetMessage(i, nullptr, &bytes)) && bytes, "Cannot query D3D12 message size");
		std::vector<std::byte> storage(bytes);
		auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
		check(SUCCEEDED(info.GetMessage(i, message, &bytes)), "Cannot read D3D12 message");
		if (message->Severity > D3D12_MESSAGE_SEVERITY_WARNING) continue;
		std::fprintf(stderr, "D3D12 #%u: %s\n", static_cast<uint32_t>(message->ID), message->pDescription);
		++issues;
	}
	check(!issues && !info.GetNumMessagesDiscardedByMessageCountLimit(), "D3D12 validation reported or discarded messages");
}

}  // namespace


int main()
try
{
	using namespace render;
	Microsoft::WRL::ComPtr<ID3D12Debug1> debug;
	check(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))), "GPU-based validation unavailable");
	debug->EnableDebugLayer();
	debug->SetEnableGPUBasedValidation(TRUE);
	auto device = IRenderDevice::create<ERenderAPI::kD3D12>({ .enable_debug_validation_layer = true });
	check(device != nullptr, "D3D12 device unavailable");
	if (const auto* reason = dxrSupportFailure(device->getInfo().ray_tracing); *reason)
	{
		std::printf("SKIP DXR acceleration structures: %s\n", reason);
		return 0;
	}
	auto& native = static_cast<D3D12RenderDevice&>(*device);
	Microsoft::WRL::ComPtr<ID3D12InfoQueue> info;
	check(SUCCEEDED(native.getD3D12Device()->QueryInterface(IID_PPV_ARGS(&info))), "D3D12 debug layer unavailable");
	auto& resources = device->getResourceManager();
	// Check the allocations owned by this test, including the TLAS update scratch.
	const auto live_buffers = [&resources]()
	{
		const auto entries = resources.getGpuMemoryBreakdown();
		return std::count_if(entries.begin(), entries.end(), [](const auto& entry) { return entry.group == EGpuMemoryGroup::kBVH; });
	};
	const auto baseline = live_buffers();
	checkBuildAndUpdate(native);
	resources.deferredReleases().collect();
	checkValidation(*info.Get());
	check(live_buffers() == baseline, "DXR resources still allocated after shutdown");
	std::puts("PASS DXR acceleration structures, D3D12 validation clean");
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
