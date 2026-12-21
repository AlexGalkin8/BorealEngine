#pragma once

#include <radeonrays_dx.h>

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>
#include <vector>


namespace render {

class D3D12RenderDevice;
class IBuffer;
class ICommandList;
struct RayTracingInstance;


class RadeonRaysContext final
{
public:
	static std::unique_ptr<RadeonRaysContext> create(D3D12RenderDevice& device);
	~RadeonRaysContext();

	RadeonRaysContext(const RadeonRaysContext&) = delete;
	RadeonRaysContext& operator=(const RadeonRaysContext&) = delete;

	struct ReleaseBuffer
	{
		const RadeonRaysContext* owner = nullptr;
		void operator()(RRDevicePtr handle) const;
	};
	using Buffer = std::unique_ptr<std::remove_pointer_t<RRDevicePtr>, ReleaseBuffer>;

	// Prepare SDK bindings before recording compaction or changing resource states.
	struct Trace
	{
		Buffer geometry;
		Buffer rays;
		Buffer hits;
		Buffer scratch;
		Buffer indirect_count;
		RRCommandStream stream = nullptr;
	};

	Buffer wrapBuffer(IBuffer& buffer, size_t offset = 0) const;
	bool getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
		size_t& result, size_t& scratch) const;
	bool build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count,
		uint32_t triangle_count, IBuffer& result, IBuffer& scratch, size_t result_offset);
	bool supportsInstancing() const;
	bool getSceneBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const;
	bool buildScene(ICommandList& commands, std::span<const RayTracingInstance> instances, const Buffer& scene,
		IBuffer& scratch, bool shared_blas);

	bool getTraceSize(uint32_t ray_count, size_t& size) const;
	RRCommandStream wrapCommands(ICommandList& commands);
	bool trace(const Trace& bindings, const Buffer* scene, uint32_t count, bool closest_hit) const;
	void recordSubmission(uint64_t fence);

private:
	explicit RadeonRaysContext(D3D12RenderDevice& device);

	struct Stream
	{
		RRCommandStream handle = nullptr;
		uint64_t fence = 0;
	};

	D3D12RenderDevice& device_;
	HMODULE module_ = nullptr;
	RRContext context_ = nullptr;
	std::vector<Stream> streams_;
	decltype(&rrCreateContextDX) create_context_ = nullptr;
	decltype(&rrDestroyContext) destroy_context_ = nullptr;
	decltype(&rrGetDevicePtrFromD3D12Resource) wrap_buffer_ = nullptr;
	decltype(&rrReleaseDevicePtr) release_buffer_ = nullptr;
	decltype(&rrGetCommandStreamFromD3D12CommandList) wrap_list_ = nullptr;
	decltype(&rrReleaseExternalCommandStream) release_list_ = nullptr;
	decltype(&rrGetTraceMemoryRequirements) trace_sizes_ = nullptr;
	decltype(&rrGetGeometryBuildMemoryRequirements) build_sizes_ = nullptr;
	decltype(&rrCmdBuildGeometry) build_ = nullptr;
	decltype(&rrCmdIntersect) trace_ = nullptr;
	decltype(&rrGetSceneBuildMemoryRequirements) scene_build_sizes_ = nullptr;
	decltype(&rrCmdBuildScene) build_scene_ = nullptr;
};

}  // namespace render
