#include <engine/core/utility/profilerinterface.h>

#ifdef BOREAL_USE_TRACY
#include <tracy/Tracy.hpp>
#include <tracy/TracyC.h>

#include <algorithm>
#include <atomic>
#include <limits>
#include <mutex>
#include <span>
#include <unordered_map>
#endif


namespace core {

#ifdef BOREAL_USE_TRACY
namespace {

constexpr double kNanosecondsPerSecond = 1'000'000'000.0;

struct GpuQueueContext
{
	int32_t id = tracy::InvalidGpuContextId;
	uint64_t announced_capture_id = 0;
	uint64_t calibrated_gpu_time = 0;
	uint64_t calibrated_cpu_time = 0;
};


uint64_t getTracyCaptureId()
{
	tracy::Profiler& profiler = tracy::GetProfiler();
	const uint64_t capture_id = profiler.ConnectionId();
	return profiler.IsConnected() && capture_id == profiler.ConnectionId() ? capture_id : 0;
}


template <class WriteEvent>
bool sendGpuEvent(uint64_t capture_id, tracy::QueueType type, WriteEvent write_event)
{
	tracy::QueueItem* item = tracy::Profiler::QueueSerial();
	// Tracy clears the serial queue before opening a new connection. Check under the same lock.
	const bool active = getTracyCaptureId() == capture_id;
	tracy::MemWrite(&item->hdr.type, active ? type : tracy::QueueType::KeepAlive);
	if (active)
	{
		write_event(*item);
	}
	tracy::Profiler::QueueSerialFinish();
	return active;
}


bool announceGpuQueue(const GpuQueueTiming& queue, GpuQueueContext& context)
{
	if (context.id == tracy::InvalidGpuContextId)
	{
		context.id = tracy::NextGpuContextId();
		if (context.id == tracy::InvalidGpuContextId)
		{
			return false;
		}
	}
	const uint8_t context_id = static_cast<uint8_t>(context.id);
	const float period = static_cast<float>(kNanosecondsPerSecond / static_cast<double>(queue.gpu_frequency));
	const tracy::GpuContextType type = queue.api == EGpuApi::kD3D12 ? tracy::GpuContextType::Direct3D12 : tracy::GpuContextType::Custom;
	const GpuClockCalibration& calibration = queue.calibration;
	if (!sendGpuEvent(calibration.capture_id, tracy::QueueType::GpuNewContext, [&](tracy::QueueItem& item)
	{
		tracy::MemWrite(&item.gpuNewContext.cpuTime, calibration.observer_ticks);
		tracy::MemWrite(&item.gpuNewContext.gpuTime, static_cast<int64_t>(calibration.gpu_ticks));
		tracy::MemWrite(&item.gpuNewContext.thread, uint32_t{0});
		tracy::MemWrite(&item.gpuNewContext.period, period);
		tracy::MemWrite(&item.gpuNewContext.context, context_id);
		tracy::MemWrite(&item.gpuNewContext.flags, tracy::GpuContextCalibration);
		tracy::MemWrite(&item.gpuNewContext.type, type);
	}) || !sendGpuEvent(calibration.capture_id, tracy::QueueType::GpuContextName, [&](tracy::QueueItem& item)
	{
		// Queue names have static storage. Tracy reuses their address as the name ID.
		tracy::MemWrite(&item.gpuContextNameFat.ptr, reinterpret_cast<uint64_t>(queue.name.data()));
		tracy::MemWrite(&item.gpuContextNameFat.size, static_cast<uint16_t>(queue.name.size()));
		tracy::MemWrite(&item.gpuContextNameFat.context, context_id);
	}))
	{
		return false;
	}
	context.announced_capture_id = calibration.capture_id;
	context.calibrated_gpu_time = calibration.gpu_ticks;
	context.calibrated_cpu_time = calibration.cpu_ticks;
	return true;
}


void updateGpuCalibration(const GpuQueueTiming& queue, GpuQueueContext& context)
{
	const GpuClockCalibration& calibration = queue.calibration;
	if (calibration.gpu_ticks <= context.calibrated_gpu_time || calibration.cpu_ticks <= context.calibrated_cpu_time)
	{
		return;
	}
	const double cpu_period = kNanosecondsPerSecond / static_cast<double>(queue.cpu_frequency);
	const int64_t cpu_delta = static_cast<int64_t>(static_cast<double>(calibration.cpu_ticks - context.calibrated_cpu_time) * cpu_period);
	if (sendGpuEvent(calibration.capture_id, tracy::QueueType::GpuCalibration, [&](tracy::QueueItem& item)
	{
		tracy::MemWrite(&item.gpuCalibration.gpuTime, static_cast<int64_t>(calibration.gpu_ticks));
		tracy::MemWrite(&item.gpuCalibration.cpuTime, calibration.observer_ticks);
		tracy::MemWrite(&item.gpuCalibration.cpuDelta, cpu_delta);
		tracy::MemWrite(&item.gpuCalibration.context, static_cast<uint8_t>(context.id));
	}))
	{
		context.calibrated_gpu_time = calibration.gpu_ticks;
		context.calibrated_cpu_time = calibration.cpu_ticks;
	}
}


template <class VisitEdge>
bool visitGpuZoneEdges(std::span<const GpuTimingSample> samples, VisitEdge visit_edge)
{
	uint32_t open_zone = kNoGpuTimingParent;
	const auto close_to_parent = [&](uint32_t parent)
	{
		while (open_zone != parent)
		{
			if (open_zone == kNoGpuTimingParent || !visit_edge(open_zone, false))
			{
				return false;
			}
			open_zone = samples[open_zone].parent_index;
		}
		return true;
	};

	for (uint32_t index = 0; index < samples.size(); ++index)
	{
		if (!close_to_parent(samples[index].parent_index) || !visit_edge(index, true))
		{
			return false;
		}
		open_zone = index;
	}
	return close_to_parent(kNoGpuTimingParent);
}


bool validateGpuTimings(std::span<const GpuTimingSample> samples, uint64_t capture_id)
{
	const uint32_t cpu_thread = samples.front().cpu_thread;
	int64_t previous_cpu_time = (std::numeric_limits<int64_t>::min)();
	uint64_t previous_gpu_time = 0;
	return visitGpuZoneEdges(samples, [&](uint32_t index, bool begin)
	{
		const GpuTimingSample& sample = samples[index];
		if (begin && (sample.capture_id != capture_id || sample.cpu_thread != cpu_thread || sample.name.empty()))
		{
			return false;
		}
		const int64_t cpu_time = begin ? sample.cpu_begin : sample.cpu_end;
		const uint64_t gpu_time = begin ? sample.gpu_begin : sample.gpu_end;
		if (cpu_time < previous_cpu_time || gpu_time < previous_gpu_time || gpu_time > static_cast<uint64_t>(INT64_MAX))
		{
			return false;
		}
		previous_cpu_time = cpu_time;
		previous_gpu_time = gpu_time;
		return true;
	});
}


class TracyProfiler final : public IProfiler
{
public:
	uint64_t getCaptureId() const override { return getTracyCaptureId(); }
	int64_t getCpuTimestamp() const override { return tracy::Profiler::GetTime(); }
	uint32_t getCpuThread() const override { return tracy::GetThreadHandle(); }

	CpuZone beginCpuZone(std::string_view name, const std::source_location& location) override
	{
		if (getCaptureId() == 0)
		{
			return {};
		}
		const std::string_view file = location.file_name();
		const std::string_view function = location.function_name();
		constexpr size_t kPacketOverhead = sizeof(uint16_t) + 2 * sizeof(uint32_t) + 2;
		constexpr size_t kMaxPacketSize = (std::numeric_limits<uint16_t>::max)();
		const size_t name_capacity = kMaxPacketSize - std::min(kPacketOverhead + file.size() + function.size(), kMaxPacketSize);
		if (name_capacity == 0)
		{
			return {};
		}
		const uint64_t source = tracy::Profiler::AllocSourceLocation(location.line(), file.data(), file.size(), function.data(),
			function.size(), name.data(), std::min(name.size(), name_capacity));
		const TracyCZoneCtx zone = ___tracy_emit_zone_begin_alloc_callstack(source, TRACY_CALLSTACK, 1);
		return zone.active ? CpuZone{ zone.connectionId, zone.id, true } : CpuZone{};
	}

	void endCpuZone(CpuZone zone) override
	{
		if (zone.active)
		{
			___tracy_emit_zone_end({ zone.id, 1, zone.capture_id });
		}
	}

	void recordGpuTimings(const GpuQueueTiming& queue, std::span<const GpuTimingSample> samples) override;
	void releaseGpuQueue(uint64_t queue_id) override;

	void markFrame() override { FrameMark; }
	void recordPlot(const char* name, int64_t value) override { TracyPlot(name, value); }
	void recordMessage(std::string_view message) override { TracyMessage(message.data(), message.size()); }

	void recordFrameImage(uint64_t capture_id, const void* pixels, uint16_t width, uint16_t height, uint8_t offset) override
	{
		if (capture_id != 0 && capture_id == getCaptureId())
		{
			FrameImage(pixels, width, height, offset, false);
		}
	}

	void registerTriggers(std::initializer_list<Trigger> triggers, TriggerCallback callback) override
	{
		trigger_callback_.store(callback, std::memory_order_release);
		TracyParameterRegister([](void*, uint32_t id, int32_t)
		{
			trigger_callback_.load(std::memory_order_acquire)(id);
		}, nullptr);
		for (const Trigger& trigger : triggers)
		{
			TracyParameterSetup(trigger.id, trigger.name, TracyParamTypeTrigger, 0);
		}
	}

private:
	std::mutex gpu_contexts_mutex_;
	std::unordered_map<uint64_t, GpuQueueContext> gpu_contexts_;
	inline static std::atomic<TriggerCallback> trigger_callback_{nullptr};
};


void TracyProfiler::recordGpuTimings(const GpuQueueTiming& queue, std::span<const GpuTimingSample> samples)
{
	constexpr size_t kMaxZones = (static_cast<size_t>(UINT16_MAX) + 1) / 2;
	const uint64_t capture_id = queue.calibration.capture_id;
	if (queue.id == 0 || queue.gpu_frequency == 0 || queue.cpu_frequency == 0 || capture_id == 0 || capture_id != getCaptureId() ||
		samples.empty() || samples.size() > kMaxZones || !validateGpuTimings(samples, capture_id))
	{
		return;
	}

	const std::lock_guard<std::mutex> lock(gpu_contexts_mutex_);
	GpuQueueContext& context = gpu_contexts_[queue.id];
	if (context.announced_capture_id != capture_id && !announceGpuQueue(queue, context))
	{
		return;
	}
	updateGpuCalibration(queue, context);
	const uint8_t context_id = static_cast<uint8_t>(context.id);

	constexpr std::string_view source = __FILE__;
	const std::string_view function = __func__;
	constexpr size_t kSourceLocationOverhead = sizeof(uint16_t) + 2 * sizeof(uint32_t) + 2;
	const size_t name_capacity = UINT16_MAX - kSourceLocationOverhead - source.size() - function.size();
	// Tracy builds the child tree from the marker stack and resolves each edge by its query ID.
	visitGpuZoneEdges(samples, [&](uint32_t index, bool begin)
	{
		const GpuTimingSample& sample = samples[index];
		const uint16_t query = static_cast<uint16_t>(2 * index + (begin ? 0 : 1));
		const bool sent = begin ? sendGpuEvent(capture_id, tracy::QueueType::GpuZoneBeginAllocSrcLocSerial, [&](tracy::QueueItem& item)
		{
			const uint64_t location = tracy::Profiler::AllocSourceLocation(__LINE__, source.data(), source.size(),
				function.data(), function.size(), sample.name.data(), std::min(sample.name.size(), name_capacity));
			tracy::MemWrite(&item.gpuZoneBegin.cpuTime, sample.cpu_begin);
			tracy::MemWrite(&item.gpuZoneBegin.thread, sample.cpu_thread);
			tracy::MemWrite(&item.gpuZoneBegin.srcloc, location);
			tracy::MemWrite(&item.gpuZoneBegin.queryId, query);
			tracy::MemWrite(&item.gpuZoneBegin.context, context_id);
		}) : sendGpuEvent(capture_id, tracy::QueueType::GpuZoneEndSerial, [&](tracy::QueueItem& item)
		{
			tracy::MemWrite(&item.gpuZoneEnd.cpuTime, sample.cpu_end);
			tracy::MemWrite(&item.gpuZoneEnd.thread, sample.cpu_thread);
			tracy::MemWrite(&item.gpuZoneEnd.queryId, query);
			tracy::MemWrite(&item.gpuZoneEnd.context, context_id);
		});
		return sent && sendGpuEvent(capture_id, tracy::QueueType::GpuTime, [&](tracy::QueueItem& item)
		{
			tracy::MemWrite(&item.gpuTime.gpuTime, static_cast<int64_t>(begin ? sample.gpu_begin : sample.gpu_end));
			tracy::MemWrite(&item.gpuTime.queryId, query);
			tracy::MemWrite(&item.gpuTime.context, context_id);
		});
	});
}


void TracyProfiler::releaseGpuQueue(uint64_t queue_id)
{
	const std::lock_guard<std::mutex> lock(gpu_contexts_mutex_);
	gpu_contexts_.erase(queue_id);
}

}  // namespace
#endif


IProfiler* IProfiler::get()
{
#ifdef BOREAL_USE_TRACY
	static TracyProfiler profiler;
	return &profiler;
#else
	return nullptr;
#endif
}

}  // namespace core
