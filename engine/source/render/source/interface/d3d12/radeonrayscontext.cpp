#include "radeonrayscontext.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include <engine/render/interface/raytracing.h>
#include "d3d12renderdevice.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>


namespace render {

std::unique_ptr<RadeonRaysContext> RadeonRaysContext::create(D3D12RenderDevice& device)
{
	std::array<wchar_t, 32768> filename{};
	const DWORD length = GetModuleFileNameW(nullptr, filename.data(), static_cast<DWORD>(filename.size()));
	if (length == 0 || length >= filename.size())
	{
		LOG_WARNING("Radeon Rays", "Cannot locate the executable directory (Win32 error {}).", GetLastError());
		return nullptr;
	}
	const auto dll = std::filesystem::path(filename.data()).parent_path() / L"boreal-radeonrays.dll";
	auto sdk = std::unique_ptr<RadeonRaysContext>(new RadeonRaysContext(device));
	sdk->module_ = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
	if (!sdk->module_)
	{
		const DWORD error = GetLastError();
		LOG_WARNING("Radeon Rays", "Cannot load '{}' or its dependencies (Win32 error {}).", utility::translateWStringToString(dll.native()), error);
		return nullptr;
	}

	const char* missing_export = nullptr;
	const auto bind = [module = sdk->module_, &missing_export]<typename Proc>(Proc& proc, const char* name)
	{
		const FARPROC address = GetProcAddress(module, name);
		if (!address) missing_export = name;
		static_assert(sizeof(proc) == sizeof(address));
		std::memcpy(&proc, &address, sizeof(proc));
		return proc != nullptr;
	};

	if (!bind(sdk->create_context_, "rrCreateContextDX") || !bind(sdk->destroy_context_, "rrDestroyContext") ||
		!bind(sdk->wrap_buffer_, "rrGetDevicePtrFromD3D12Resource") || !bind(sdk->release_buffer_, "rrReleaseDevicePtr") ||
		!bind(sdk->wrap_list_, "rrGetCommandStreamFromD3D12CommandList") || !bind(sdk->release_list_, "rrReleaseExternalCommandStream") ||
		!bind(sdk->trace_sizes_, "rrGetTraceMemoryRequirements") || !bind(sdk->build_sizes_, "rrGetGeometryBuildMemoryRequirements") ||
		!bind(sdk->build_, "rrCmdBuildGeometry") || !bind(sdk->trace_, "rrCmdIntersect"))
	{
		LOG_WARNING("Radeon Rays", "Incompatible boreal-radeonrays.dll. Missing required export '{}'.", missing_export);
		return nullptr;
	}
#ifdef BOREAL_DEPLOY
	// This optional SDK export controls logging for all contexts in the process.
	decltype(&rrSetLogLevel) set_log_level = nullptr;
	if (bind(set_log_level, "rrSetLogLevel") && set_log_level(RR_LOG_LEVEL_WARN) != RR_SUCCESS)
	{
		LOG_WARNING("Radeon Rays", "Cannot restrict SDK logging to warnings and errors.");
	}
#endif
	const RRError error = sdk->create_context_(RR_API_VERSION, device.getD3D12Device(), device.getDirectCommandQueue(), &sdk->context_);
	if (error != RR_SUCCESS)
	{
		const auto kernels = dll.parent_path() / L"radeonrays-kernels";
		std::error_code ec;
		if (!std::filesystem::is_directory(kernels, ec))
		{
			LOG_WARNING("Radeon Rays", "Cannot access '{}'. Restore the kernel directory next to boreal-radeonrays.dll.",
				utility::translateWStringToString(kernels.native()));
		}
		else
		{
			LOG_WARNING("Radeon Rays", "rrCreateContextDX failed (RR error {}). Kernel directory '{}'.",
				static_cast<int>(error), utility::translateWStringToString(kernels.native()));
		}
		return nullptr;
	}
	uint32_t (*scene_patch_version)() = nullptr;
	if (bind(scene_patch_version, "rrBorealScenePatchVersion") && scene_patch_version() == 1)
	{
		bind(sdk->scene_build_sizes_, "rrGetSceneBuildMemoryRequirements");
		bind(sdk->build_scene_, "rrCmdBuildScene");
	}
	return sdk;
}


RadeonRaysContext::RadeonRaysContext(D3D12RenderDevice& device)
	: device_(device)
{
}


RadeonRaysContext::~RadeonRaysContext()
{
	// The owning tracer waits for the last submission before releasing the SDK.
	for (const auto& stream : streams_)
	{
		release_list_(context_, stream.handle);
	}
	if (context_)
	{
		destroy_context_(context_);
	}
	if (module_)
	{
		FreeLibrary(module_);
	}
}


void RadeonRaysContext::ReleaseBuffer::operator()(RRDevicePtr handle) const
{
	owner->release_buffer_(owner->context_, handle);
}


RadeonRaysContext::Buffer RadeonRaysContext::wrapBuffer(IBuffer& buffer, size_t offset) const
{
	RRDevicePtr handle = nullptr;
	const auto& native = static_cast<D3D12Buffer&>(buffer);
	if (wrap_buffer_(context_, native.getResource(), offset, &handle) != RR_SUCCESS)
	{
		return {};
	}
	return Buffer(handle, ReleaseBuffer{ this });
}


RRCommandStream RadeonRaysContext::wrapCommands(ICommandList& commands)
{
	auto& native = static_cast<D3D12CommandList&>(commands);
	RRCommandStream stream = nullptr;
	if (wrap_list_(context_, native.getD3D12CommandList(), &stream) != RR_SUCCESS)
	{
		return nullptr;
	}
	streams_.push_back({ stream });
	return stream;
}


void RadeonRaysContext::recordSubmission(uint64_t fence)
{
	std::erase_if(streams_, [this, fence](Stream& stream)
	{
		if (stream.fence == 0)
		{
			stream.fence = fence;
		}
		if (stream.fence == 0 || !device_.isDirectQueueComplete(stream.fence))
		{
			return false;
		}
		release_list_(context_, stream.handle);
		return true;
	});
}


bool RadeonRaysContext::getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
	size_t& result, size_t& scratch) const
{
	const auto vertex_pointer = wrapBuffer(vertices);
	const auto index_pointer = wrapBuffer(indices);
	RRTriangleMeshPrimitive mesh{ vertex_pointer.get(), vertex_count, 12, index_pointer.get(), triangle_count, RR_INDEX_TYPE_UINT32 };
	RRGeometryBuildInput geometry{ RR_PRIMITIVE_TYPE_TRIANGLE_MESH, 1, { &mesh } };
	RRBuildOptions options{};
	RRMemoryRequirements requirements{};
	if (!mesh.vertices || !mesh.triangle_indices ||
		build_sizes_(context_, &geometry, &options, &requirements) != RR_SUCCESS)
	{
		return false;
	}
	result = requirements.result_buffer_size;
	scratch = requirements.temporary_build_buffer_size;
	return result != 0 && scratch != 0;
}


bool RadeonRaysContext::build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count,
	uint32_t triangle_count, IBuffer& result, IBuffer& scratch, size_t result_offset)
{
	const auto vertex_pointer = wrapBuffer(vertices);
	const auto index_pointer = wrapBuffer(indices);
	RRTriangleMeshPrimitive mesh{ vertex_pointer.get(), vertex_count, 12, index_pointer.get(), triangle_count, RR_INDEX_TYPE_UINT32 };
	RRGeometryBuildInput geometry{ RR_PRIMITIVE_TYPE_TRIANGLE_MESH, 1, { &mesh } };
	RRBuildOptions options{};
	const auto result_pointer = wrapBuffer(result, result_offset);
	const auto scratch_pointer = wrapBuffer(scratch);
	const RRCommandStream stream = wrapCommands(commands);
	return mesh.vertices && mesh.triangle_indices && result_pointer && scratch_pointer && stream &&
		build_(context_, RR_BUILD_OPERATION_BUILD, &geometry, &options, scratch_pointer.get(), result_pointer.get(), stream) == RR_SUCCESS;
}


bool RadeonRaysContext::supportsInstancing() const
{
	return scene_build_sizes_ && build_scene_;
}


bool RadeonRaysContext::getSceneBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const
{
	if (!supportsInstancing() || instance_count == 0)
	{
		return false;
	}
	RRSceneBuildInput input{ nullptr, instance_count };
	RRBuildOptions options{};
	RRMemoryRequirements requirements{};
	if (scene_build_sizes_(context_, &input, &options, &requirements) != RR_SUCCESS)
	{
		return false;
	}
	result = requirements.result_buffer_size;
	scratch = requirements.temporary_build_buffer_size;
	return result != 0 && scratch != 0;
}

bool RadeonRaysContext::buildScene(ICommandList& commands, std::span<const RayTracingInstance> instances,
	const Buffer& scene, IBuffer& scratch, bool shared_blas)
{
	if (!supportsInstancing() || instances.empty() || instances.size() > UINT32_MAX || !scene)
	{
		return false;
	}

	std::vector<Buffer> handles;
	std::vector<RRInstance> native_instances;
	handles.reserve(instances.size());
	native_instances.reserve(instances.size());
	for (const auto& instance : instances)
	{
		if (!instance.geometry || (!shared_blas && instance.geometry_offset != 0))
		{
			return false;
		}
		auto& geometry = handles.emplace_back(wrapBuffer(*instance.geometry, instance.geometry_offset));
		if (!geometry)
		{
			return false;
		}
		const auto& m = instance.world;
		native_instances.push_back({ geometry.get(),
			{ { m.m00, m.m01, m.m02, m.m03 }, { m.m10, m.m11, m.m12, m.m13 }, { m.m20, m.m21, m.m22, m.m23 } } });
	}
	const auto scratch_pointer = wrapBuffer(scratch);
	const auto stream = wrapCommands(commands);
	if (!scratch_pointer || !stream)
	{
		return false;
	}
	RRSceneBuildInput input{ native_instances.data(), static_cast<uint32_t>(instances.size()) };
	RRBuildOptions options{};
	const auto error = build_scene_(context_, &input, &options, scratch_pointer.get(), scene.get(), stream);
	static_cast<D3D12CommandList&>(commands).restoreDescriptorHeap();
	return error == RR_SUCCESS;
}


bool RadeonRaysContext::getTraceSize(uint32_t ray_count, size_t& size) const
{
	return trace_sizes_(context_, ray_count, &size) == RR_SUCCESS && size != 0;
}


bool RadeonRaysContext::trace(const Trace& bindings, const Buffer* scene, uint32_t count, bool closest_hit) const
{
	const RRIntersectQuery query = closest_hit ? RR_INTERSECT_QUERY_CLOSEST : RR_INTERSECT_QUERY_ANY;
	const RRIntersectQueryOutput output = closest_hit ? RR_INTERSECT_QUERY_OUTPUT_FULL_HIT : RR_INTERSECT_QUERY_OUTPUT_INSTANCE_ID;
	return trace_(context_, scene ? scene->get() : bindings.geometry.get(), query, bindings.rays.get(), count,
		bindings.indirect_count.get(), output, bindings.hits.get(), bindings.scratch.get(), bindings.stream) == RR_SUCCESS;
}

}  // namespace render
