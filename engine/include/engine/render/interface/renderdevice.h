#pragma once

#include "common.h"

#include "texture.h"
#include "buffer.h"
#include <engine/render/raytracingbackend.h>
#ifndef BOREAL_DEPLOY
#include <engine/render/debug/gpuframecapturer.h>

#include <array>
#endif

#include <cstdint>
#include <filesystem>
#include <memory>


namespace core {
class IProfiler;
class JobManager;
}  // namespace core

namespace platform {
class IWindow;
}  // namespace platform

namespace render {
class ISwapChain;
class ICommandList;
class ITextureReadback;
class IPipelineStateManager;
class GpuResourceManager;
}  // namespace render


namespace render {

struct VideoMemorySegment
{
	uint64_t usage = 0;
	uint64_t budget = 0;
	bool available = false;
};

struct VideoMemoryStatistics
{
	VideoMemorySegment local;
	VideoMemorySegment non_local;
};

#ifndef BOREAL_DEPLOY
struct GpuHeapStatistics
{
	uint64_t allocation_bytes = 0;
	uint64_t block_bytes = 0;
	uint32_t allocation_count = 0;
	uint32_t block_count = 0;
};

struct GpuAllocatorStatistics
{
	GpuHeapStatistics gpu;
	GpuHeapStatistics upload;
	GpuHeapStatistics readback;
	GpuHeapStatistics total;
};

struct DescriptorHeapStatistics
{
	uint32_t capacity = 0;
	uint32_t used = 0;
	uint32_t peak_used = 0;
};

struct DescriptorStatistics
{
	DescriptorHeapStatistics rtv;
	DescriptorHeapStatistics dsv;
	DescriptorHeapStatistics cpu_cbv_srv_uav;
	DescriptorHeapStatistics shader_visible_cbv_srv_uav;
	uint32_t largest_shader_visible_free_range = 0;
};

struct GpuQueueWork
{
	uint64_t microseconds = 0;
	uint64_t command_lists = 0;
};

using GpuWorkStatistics = std::array<GpuQueueWork, 3>;
#endif


class IRenderDevice : public utility::NonCopyable
{
	friend class GpuResourceManager;
public:
	struct Info
	{
		RayTracingDeviceSupport ray_tracing;
		bool supports_wave_operations = false;
		bool supports_unbounded_srv_tables = false;
		// Indexed draws can change vertex/index buffers and root constants inside a command stream.
		bool supports_indirect_geometry_bindings = false;
	};

	struct CreationDesc
	{
		// Request GPU validation. Debug builds also run the CPU debug layer independently.
#ifdef BOREAL_DEBUG
		bool enable_debug_validation_layer = true;
#else
		bool enable_debug_validation_layer = false;
#endif
#ifndef BOREAL_DEPLOY
		FrameCaptureSettings frame_capture;
#endif
#ifdef BOREAL_PROFILING
		// Borrows the profiler until the device and all resources it creates are destroyed.
		core::IProfiler* profiler = nullptr;
#endif
		std::filesystem::path project_shader_directory;
		// Optional. Borrowed during renderer startup and explicit shader reload only.
		core::JobManager* pipeline_jobs = nullptr;
	};

public:
	template<ERenderAPI render_api>
	static std::unique_ptr<IRenderDevice> create(const CreationDesc& creation_desc);

	const Info& getInfo() const { return render_info_; }
	IPipelineStateManager& getPipelineStateManager();
	core::JobManager* getPipelineJobs() const { return pipeline_jobs_; }
	GpuResourceManager& getResourceManager();

	// Resource creation
	virtual std::unique_ptr<ISwapChain> createSwapChain(const platform::IWindow& window) = 0;
	virtual std::unique_ptr<ITextureReadback> createTextureReadback(const ITexture& texture) = 0;

	// Command list management
	// Separate command lists may be recorded concurrently. Each list has one recording thread at a time.
	// The queue owns the list. A null acquisition or failed submission ends recording for this device.
	// Do not retry a partially prepared batch or use a list after passing it to submitCommandList.
	[[nodiscard]] virtual ICommandList* acquireCommandList(ECommandListType type, const std::string& name) = 0;
	[[nodiscard]] virtual bool submitCommandList(ICommandList& command_list) = 0;

	virtual QueueFence executeCommandLists(ECommandListType type) = 0;
	// Frame retirement uses only the Direct timeline.
	FenceValue executeDirectCommandLists() { return executeCommandLists(ECommandListType::kDirect).value; }
	// The caller transitions the source to CopySrc and waits for the submission fence before mapping.
	virtual void copyTextureToReadback(ICommandList& commands, const ITexture& texture, ITextureReadback& readback) = 0;

	// GPU synchronization
	virtual VideoMemoryStatistics getVideoMemoryStatistics() = 0;
	// GPU ordering applies to submitted work. Neither operation flushes pending lists.
	[[nodiscard]] virtual QueueFence signalQueue(ECommandListType queue) = 0;
	// Insert a GPU wait before future submissions and signal the consumer.
	// The producer must already be signaled on this device.
	[[nodiscard]] virtual QueueFence waitQueue(ECommandListType consumer, QueueFence producer) = 0;
	virtual bool isFenceComplete(QueueFence fence) const = 0;
	// Explicit CPU wait. An empty fence succeeds immediately.
	virtual bool waitForFence(QueueFence fence) = 0;

	bool isDirectQueueComplete(FenceValue value) const { return isFenceComplete({ ECommandListType::kDirect, value }); }
	bool waitForDirectQueue(FenceValue value) { return waitForFence({ ECommandListType::kDirect, value }); }
	virtual bool waitGpuIdle() = 0;
	// Call after all producers have stopped, before destroying resources used by submitted command lists.
	virtual void waitForShutdown() = 0;
	// A failed submission or removed device can leave an issued fence permanently unreachable.
	virtual bool hasSubmissionFailure() const = 0;

	// Destruction only, after recording has stopped. Execute may reach the GPU even if Signal failed.
	// In that case the last published Direct fence no longer covers every use of the owner's resources.
	void waitForDirectRelease(FenceValue last_use)
	{
		if (hasSubmissionFailure() || last_use == kInvalidFenceValue ||
			(last_use && !isDirectQueueComplete(last_use) && !waitForDirectQueue(last_use)))
		{
			waitForShutdown();
		}
	}

#ifdef BOREAL_PROFILING
	virtual void collectGpuTimings() = 0;
	virtual void collectMemoryStatistics() = 0;
#endif
#ifndef BOREAL_DEPLOY
	// Call on the render owner between frames, with no command lists being recorded or awaiting submission.
	virtual void reloadChangedShaders() = 0;
	// Publish completed replacements between submissions. Returns true while compiling.
	virtual bool pollShaderReload() = 0;
	// On the render owner, stop claiming work and join active compilers without replacing live pipelines.
	virtual void cancelShaderReload() = 0;
	// Detailed heap walk. Sample only while the memory inspector is open.
	virtual GpuAllocatorStatistics getGpuAllocatorStatistics() const = 0;
	virtual DescriptorStatistics getDescriptorStatistics() const = 0;
	virtual uint64_t getAdapterIdentifier() const = 0;
	virtual GpuWorkStatistics getGpuWorkStatistics() const = 0;
	virtual void resetDescriptorPeaks() = 0;
	virtual void setGpuWorkCollectionEnabled(bool enabled) = 0;
	virtual float readFloatTexturePixel(ITexture& texture, uint32_t x, uint32_t y) = 0;
	void requestFrameCapture();
	bool hasFrameCapturer() const { return frame_capturer_ != nullptr; }
	bool beginFrameCapture();
	void endFrameCapture();
#endif

	virtual ~IRenderDevice();

protected:
	IRenderDevice();

	// Low-level factories transfer ownership only to the resource manager.
	virtual std::unique_ptr<ITexture> createTexture(const ITexture::Desc& desc) = 0;
	virtual std::unique_ptr<IBuffer> createBuffer(const IBuffer::Desc& desc) = 0;

protected:
	Info render_info_;
	std::unique_ptr<GpuResourceManager> resource_manager_;
	core::JobManager* pipeline_jobs_ = nullptr;
	std::unique_ptr<IPipelineStateManager> pipeline_state_manager_;

#ifndef BOREAL_DEPLOY
private:
	std::unique_ptr<IGpuFrameCapturer> frame_capturer_;
#endif
};

}  // namespace render
