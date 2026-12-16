#include "d3d12radeonrays.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"
#include "interface/gpuresourcemanager.h"
#include "pipelinestatemanager.hpp"

#include <radeonrays_dx.h>

#include <engine/core/utility/log.h>
#include <engine/render/debug/gpuprofiler.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <vector>


namespace render {

#ifndef BOREAL_DEPLOY
namespace {

constexpr uint32_t kRayStageCount = static_cast<uint32_t>(ERayTraceStage::kCount);
using TraceGpuCounts = std::array<std::array<uint32_t, 2>, kRayStageCount>;

}  // namespace
#endif

struct D3D12RadeonRays::Impl
{
	struct Stream
	{
		RRCommandStream handle = nullptr;
		uint64_t fence = 0;
	};

	struct Buffers
	{
		Impl& sdk;
		std::array<RRDevicePtr, 4> handles{};
		size_t count = 0;

		RRDevicePtr wrap(IBuffer& buffer)
		{
			RRDevicePtr& handle = handles[count++];
			const auto& native = static_cast<D3D12Buffer&>(buffer);
			return sdk.wrap_buffer(sdk.context, native.getResource(), 0, &handle) == RR_SUCCESS ? handle : nullptr;
		}

		~Buffers()
		{
			for (size_t i = 0; i < count; ++i)
			{
				if (handles[i])
				{
					sdk.release_buffer(sdk.context, handles[i]);
				}
			}
		}
	};

	RRCommandStream wrap(ICommandList& commands)
	{
		auto& native = static_cast<D3D12CommandList&>(commands);
		RRCommandStream stream = nullptr;
		if (wrap_list(context, native.getD3D12CommandList(), &stream) != RR_SUCCESS)
		{
			return nullptr;
		}
		streams.push_back({ stream });
		return stream;
	}

	~Impl()
	{
		if (last_fence != 0)
		{
			device.waitForDirectQueue(last_fence);
		}
#ifndef BOREAL_DEPLOY
		auto& resources = device.getResourceManager();
		for (const auto& readback : stats_readbacks)
		{
			if (readback.buffer)
			{
				resources.releaseBuffer(*readback.buffer);
			}
		}
		if (stats_buffer)
		{
			resources.releaseBuffer(*stats_buffer);
		}
#endif
		for (const auto& stream : streams)
		{
			release_list(context, stream.handle);
		}
		if (context)
		{
			destroy_context(context);
		}
		if (module)
		{
			FreeLibrary(module);
		}
	}

	D3D12RenderDevice& device;
	HMODULE module = nullptr;
	RRContext context = nullptr;
	uint64_t last_fence = 0;
	std::vector<Stream> streams;
	decltype(&rrCreateContextDX) create_context = nullptr;
	decltype(&rrDestroyContext) destroy_context = nullptr;
	decltype(&rrGetDevicePtrFromD3D12Resource) wrap_buffer = nullptr;
	decltype(&rrReleaseDevicePtr) release_buffer = nullptr;
	decltype(&rrGetCommandStreamFromD3D12CommandList) wrap_list = nullptr;
	decltype(&rrReleaseExternalCommandStream) release_list = nullptr;
	decltype(&rrGetTraceMemoryRequirements) trace_sizes = nullptr;
	decltype(&rrGetGeometryBuildMemoryRequirements) build_sizes = nullptr;
	decltype(&rrCmdBuildGeometry) build = nullptr;
	decltype(&rrCmdIntersect) trace = nullptr;

#ifndef BOREAL_DEPLOY
	struct StatsReadback
	{
		IBuffer* buffer = nullptr;
		FenceValue fence = 0;
		RayTraceStats stats;
	};

	void countRays(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t count, bool closest_hit, ERayTraceStage stage);
	void collectStats();

	std::array<StatsReadback, kBackBufferCount> stats_readbacks;
	std::optional<RayTraceStats> latest_stats;
	StatsReadback* active_stats = nullptr;
	IBuffer* stats_buffer = nullptr;
	IPipelineState* stats_pipeline = nullptr;
	bool stats_pipeline_attempted = false;
	bool stats_written = false;
#endif
};

#ifndef BOREAL_DEPLOY
void D3D12RadeonRays::Impl::collectStats()
{
	for (auto& readback : stats_readbacks)
	{
		if (readback.fence == 0 || !device.isDirectQueueComplete(readback.fence))
		{
			continue;
		}
		if (readback.stats.frame != 0 && (!latest_stats || latest_stats->frame < readback.stats.frame))
		{
			TraceGpuCounts counts{};
			if (readback.buffer->read(counts.data(), sizeof(counts)))
			{
				for (uint32_t index = 0; index < kRayStageCount; ++index)
				{
					readback.stats.stages[index].valid = counts[index][0];
					readback.stats.stages[index].hits = counts[index][1];
				}
				latest_stats = readback.stats;
			}
		}
		readback.fence = 0;
	}
}


void D3D12RadeonRays::beginStats(bool enabled, uint64_t frame)
{
	auto& stats = *impl_;
	if (!enabled)
	{
		stats.latest_stats.reset();
		for (auto& readback : stats.stats_readbacks)
		{
			readback.stats.frame = 0;
		}
		return;
	}

	stats.collectStats();
	if (!stats.stats_pipeline_attempted)
	{
		stats.stats_pipeline_attempted = true;
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "gi/ray_trace_stats";
		desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
		desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(1);
		desc.resource_layout_state[2] = RootParameter::makeUAVDescriptor(0);
		desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(0, 3);
		stats.stats_pipeline = stats.device.getPipelineStateManager().createPipelineState(desc);
	}
	if (!stats.stats_pipeline)
	{
		return;
	}
	auto& resources = stats.device.getResourceManager();
	if (!stats.stats_buffer)
	{
		stats.stats_buffer = resources.createBuffer({ sizeof(TraceGpuCounts), 0, 8,
			EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
	}
	if (!stats.stats_buffer)
	{
		return;
	}
	for (auto& readback : stats.stats_readbacks)
	{
		if (readback.fence != 0)
		{
			continue;
		}
		if (!readback.buffer)
		{
			readback.buffer = resources.createBuffer({ sizeof(TraceGpuCounts), 0, 0, EBufferUsage::kCpuRead });
		}
		if (readback.buffer)
		{
			readback.stats = { frame };
			stats.active_stats = &readback;
			break;
		}
	}
}


void D3D12RadeonRays::Impl::countRays(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t count, bool closest_hit,
	ERayTraceStage stage)
{
	if (!active_stats || count == 0)
	{
		return;
	}

	PROFILE_GPU(commands, "Ray trace counters");
	using State = EResourceState;
	commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
	commands.transitionBuffer(hits, State::kUnorderedAccess, State::kShaderResource);
	commands.setPipelineState(*stats_pipeline);
	auto* native = commands.getD3D12CommandList();
	const auto address = [](IBuffer& buffer) { return static_cast<D3D12Buffer&>(buffer).getResource()->GetGPUVirtualAddress(); };
	native->SetComputeRootShaderResourceView(0, address(rays));
	native->SetComputeRootShaderResourceView(1, address(hits));
	native->SetComputeRootUnorderedAccessView(2, address(*stats_buffer));

	if (!stats_written)
	{
		commands.transitionBuffer(*stats_buffer, State::kCommon, State::kUnorderedAccess);
		const uint32_t reset[] = { 0, kRayStageCount, 0 };
		commands.setComputeRoot32BitConstants(3, 3, reset);
		commands.dispatch(1, 1, 1);
		stats_written = true;
	}
	commands.bufferUavBarrier(*stats_buffer);
	const auto row = static_cast<uint32_t>(stage);
	const uint32_t constants[] = { count, row, closest_hit ? 1u : 0u };
	commands.setComputeRoot32BitConstants(3, 3, constants);
	commands.dispatch((count + 1023) / 1024, 1, 1);
	active_stats->stats.stages[row].submitted += count;

	commands.transitionBuffer(rays, State::kShaderResource, State::kUnorderedAccess);
	commands.transitionBuffer(hits, State::kShaderResource, State::kUnorderedAccess);
}


void D3D12RadeonRays::finishStats()
{
	auto& stats = *impl_;
	if (!stats.stats_written)
	{
		if (stats.active_stats)
		{
			stats.active_stats = nullptr;
			stats.latest_stats.reset();
			for (auto& readback : stats.stats_readbacks)
			{
				readback.stats.frame = 0;
			}
		}
		return;
	}

	using State = EResourceState;
	auto& commands = stats.device.acquireCommandList(ECommandListType::kDirect, "Read back ray trace counters");
	commands.transitionBuffer(*stats.stats_buffer, State::kUnorderedAccess, State::kCopySrc);
	commands.copyBufferToReadback(*stats.stats_buffer, *stats.active_stats->buffer, sizeof(TraceGpuCounts));
	commands.transitionBuffer(*stats.stats_buffer, State::kCopySrc, State::kCommon);
	stats.device.submitCommandList(commands);
	stats.stats_written = false;
}


const std::optional<RayTraceStats>& D3D12RadeonRays::getStats() const
{
	return impl_->latest_stats;
}
#endif

std::unique_ptr<D3D12RadeonRays> D3D12RadeonRays::create(IRenderDevice& render_device)
{
	auto* device = dynamic_cast<D3D12RenderDevice*>(&render_device);
	if (!device)
	{
		return nullptr;
	}

	std::array<wchar_t, 32768> filename{};
	const DWORD length = GetModuleFileNameW(nullptr, filename.data(), static_cast<DWORD>(filename.size()));
	if (length == 0 || length >= filename.size())
	{
		return nullptr;
	}
	const auto dll = std::filesystem::path(filename.data()).parent_path() / L"boreal-radeonrays.dll";
	auto impl = std::unique_ptr<Impl>(new Impl{ *device });
	impl->module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
	if (!impl->module)
	{
		return nullptr;
	}

	const auto bind = [module = impl->module]<typename Proc>(Proc& proc, const char* name)
	{
		const FARPROC address = GetProcAddress(module, name);
		static_assert(sizeof(proc) == sizeof(address));
		std::memcpy(&proc, &address, sizeof(proc));
		return proc != nullptr;
	};

	if (!bind(impl->create_context, "rrCreateContextDX") || !bind(impl->destroy_context, "rrDestroyContext") ||
		!bind(impl->wrap_buffer, "rrGetDevicePtrFromD3D12Resource") || !bind(impl->release_buffer, "rrReleaseDevicePtr") ||
		!bind(impl->wrap_list, "rrGetCommandStreamFromD3D12CommandList") || !bind(impl->release_list, "rrReleaseExternalCommandStream") ||
		!bind(impl->trace_sizes, "rrGetTraceMemoryRequirements") || !bind(impl->build_sizes, "rrGetGeometryBuildMemoryRequirements") ||
		!bind(impl->build, "rrCmdBuildGeometry") || !bind(impl->trace, "rrCmdIntersect"))
	{
		return nullptr;
	}
	const RRError error = impl->create_context(RR_API_VERSION, device->getD3D12Device(), device->getDirectCommandQueue(), &impl->context);
	if (error != RR_SUCCESS)
	{
		LOG_WARNING("Software GI", "Radeon Rays context creation failed ({})", static_cast<int>(error));
		return nullptr;
	}
	return std::unique_ptr<D3D12RadeonRays>(new D3D12RadeonRays(std::move(impl)));
}


size_t D3D12RadeonRays::getTraceScratchSize(uint32_t ray_count) const
{
	size_t size = 0;
	return impl_->trace_sizes(impl_->context, ray_count, &size) == RR_SUCCESS ? size : 0;
}


bool D3D12RadeonRays::getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, size_t& result, size_t& scratch) const
{
	Impl::Buffers buffers{ *impl_ };
	RRTriangleMeshPrimitive mesh{ buffers.wrap(vertices), vertex_count, 12, buffers.wrap(indices), vertex_count / 3, RR_INDEX_TYPE_UINT32 };
	RRGeometryBuildInput geometry{ RR_PRIMITIVE_TYPE_TRIANGLE_MESH, 1, { &mesh } };
	RRBuildOptions options{};
	RRMemoryRequirements requirements{};
	if (!mesh.vertices || !mesh.triangle_indices ||
		impl_->build_sizes(impl_->context, &geometry, &options, &requirements) != RR_SUCCESS)
	{
		return false;
	}
	result = requirements.result_buffer_size;
	scratch = requirements.temporary_build_buffer_size;
	return result != 0 && scratch != 0;
}


bool D3D12RadeonRays::build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, IBuffer& result,
	IBuffer& scratch)
{
	Impl::Buffers buffers{ *impl_ };
	RRTriangleMeshPrimitive mesh{ buffers.wrap(vertices), vertex_count, 12, buffers.wrap(indices), vertex_count / 3, RR_INDEX_TYPE_UINT32 };
	RRGeometryBuildInput geometry{ RR_PRIMITIVE_TYPE_TRIANGLE_MESH, 1, { &mesh } };
	RRBuildOptions options{};
	const RRDevicePtr result_pointer = buffers.wrap(result);
	const RRDevicePtr scratch_pointer = buffers.wrap(scratch);
	const RRCommandStream stream = impl_->wrap(commands);
	return mesh.vertices && mesh.triangle_indices && result_pointer && scratch_pointer && stream &&
		impl_->build(impl_->context, RR_BUILD_OPERATION_BUILD, &geometry, &options, scratch_pointer, result_pointer, stream) == RR_SUCCESS;
}


bool D3D12RadeonRays::trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, IBuffer& scratch, uint32_t ray_count,
	bool closest_hit, [[maybe_unused]] ERayTraceStage stage)
{
	Impl::Buffers buffers{ *impl_ };
	const RRDevicePtr geometry_pointer = buffers.wrap(geometry);
	const RRDevicePtr ray_pointer = buffers.wrap(rays);
	const RRDevicePtr hit_pointer = buffers.wrap(hits);
	const RRDevicePtr scratch_pointer = buffers.wrap(scratch);
	const RRCommandStream stream = impl_->wrap(commands);
	const RRIntersectQuery query = closest_hit ? RR_INTERSECT_QUERY_CLOSEST : RR_INTERSECT_QUERY_ANY;
	const RRIntersectQueryOutput output = closest_hit ? RR_INTERSECT_QUERY_OUTPUT_FULL_HIT : RR_INTERSECT_QUERY_OUTPUT_INSTANCE_ID;
	if (!geometry_pointer || !ray_pointer || !hit_pointer || !scratch_pointer || !stream)
	{
		return false;
	}
	const RRError result = impl_->trace(impl_->context, geometry_pointer, query, ray_pointer, ray_count, nullptr, output, hit_pointer,
		scratch_pointer, stream);
	// The SDK binds a native compute root signature, bypassing the RHI cache.
	auto& native = static_cast<D3D12CommandList&>(commands);
	native.invalidateComputeBindings();
#ifndef BOREAL_DEPLOY
	if (result == RR_SUCCESS)
	{
		impl_->countRays(native, rays, hits, ray_count, closest_hit, stage);
	}
#endif
	return result == RR_SUCCESS;
}


void D3D12RadeonRays::recordSubmission(uint64_t fence)
{
#ifndef BOREAL_DEPLOY
	if (impl_->active_stats)
	{
		impl_->active_stats->fence = fence;
		impl_->active_stats = nullptr;
	}
#endif
	if (fence != 0)
	{
		impl_->last_fence = fence;
	}
	std::erase_if(impl_->streams, [this, fence](Impl::Stream& stream)
	{
		if (stream.fence == 0)
		{
			stream.fence = fence;
		}
		if (stream.fence == 0 || !impl_->device.isDirectQueueComplete(stream.fence))
		{
			return false;
		}
		impl_->release_list(impl_->context, stream.handle);
		return true;
	});
}


D3D12RadeonRays::~D3D12RadeonRays() = default;


D3D12RadeonRays::D3D12RadeonRays(std::unique_ptr<Impl> impl)
	: impl_(std::move(impl))
{
}

}  // namespace render
