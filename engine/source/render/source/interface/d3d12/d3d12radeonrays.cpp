#include "d3d12radeonrays.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"

#include <radeonrays_dx.h>

#include <engine/core/utility/log.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <vector>


namespace render {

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
};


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
	bool closest_hit)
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
	static_cast<D3D12CommandList&>(commands).invalidateComputeBindings();
	return result == RR_SUCCESS;
}


void D3D12RadeonRays::recordSubmission(uint64_t fence)
{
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
