#include <engine/core/utility/profilerinterface.h>

#ifdef BOREAL_USE_TRACY
#include <tracy/Tracy.hpp>
#include <tracy/TracyC.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <span>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#endif


namespace core {

#ifdef BOREAL_USE_TRACY
namespace {

constexpr double kNanosecondsPerSecond = 1'000'000'000.0;
constexpr size_t kMaxTracyTextLength = (std::numeric_limits<uint16_t>::max)() - 1;
constexpr uint32_t kMaxCallstackDepth = 62;

struct GpuQueueContext
{
	int32_t id = tracy::InvalidGpuContextId;
	uint64_t announced_capture_id = 0;
	uint64_t calibrated_gpu_time = 0;
	uint64_t calibrated_cpu_time = 0;
};

struct MemoryAllocation
{
	const char* pool;
	uint64_t size;
};

tracy::PlotFormatType translatePlotFormatToTracy(EProfilePlotFormat format)
{
	switch (format)
	{
	case EProfilePlotFormat::kMemory: return tracy::PlotFormatType::Memory;
	case EProfilePlotFormat::kPercentage: return tracy::PlotFormatType::Percentage;
	default: return tracy::PlotFormatType::Number;
	}
}

uint8_t translateParameterTypeToTracy(EProfileParameterType type)
{
	switch (type)
	{
	case EProfileParameterType::kBool: return TracyParamTypeBool;
	case EProfileParameterType::kInt: return TracyParamTypeInt;
	default: return TracyParamTypeTrigger;
	}
}


uint64_t getTracyCaptureId()
{
	tracy::Profiler& profiler = tracy::GetProfiler();
	const uint64_t capture_id = profiler.ConnectionId();
	return profiler.IsConnected() && capture_id == profiler.ConnectionId() ? capture_id : 0;
}


template <class WriteEvent>
bool sendSerialEvent(uint64_t capture_id, tracy::QueueType type, WriteEvent write_event)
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

class TracyMutexProfile final : public IProfiler::MutexProfile
{
public:
	explicit TracyMutexProfile(const tracy::SourceLocationData& source)
		: source_(source)
		, id_(tracy::GetLockCounter().fetch_add(1, std::memory_order_relaxed))
	{}

	void recordWait() override
	{
		recordThreadEvent(tracy::QueueType::LockWait, &tracy::QueueItem::lockWait);
	}

	void recordAcquisition() override
	{
		acquired_capture_id_ = recordThreadEvent(tracy::QueueType::LockObtain, &tracy::QueueItem::lockObtain);
	}

	void recordRelease() override
	{
		if (acquired_capture_id_ != 0)
		{
			sendSerialEvent(acquired_capture_id_, tracy::QueueType::LockRelease, [&](tracy::QueueItem& item)
			{
				tracy::MemWrite(&item.lockRelease.id, id_);
				tracy::MemWrite(&item.lockRelease.time, tracy::Profiler::GetTime());
			});
			acquired_capture_id_ = 0;
		}
	}

	~TracyMutexProfile() override
	{
		if (announced_capture_id_ != 0)
		{
			sendSerialEvent(announced_capture_id_, tracy::QueueType::LockTerminate, [&](tracy::QueueItem& item)
			{
				tracy::MemWrite(&item.lockTerminate.id, id_);
				tracy::MemWrite(&item.lockTerminate.time, tracy::Profiler::GetTime());
			});
		}
	}

private:
	template <class Event>
	uint64_t recordThreadEvent(tracy::QueueType type, Event tracy::QueueItem::* member)
	{
		if (getTracyCaptureId() == 0)
		{
			return 0;
		}

		const std::lock_guard<std::mutex> lock(events_mutex_);
		const uint64_t capture_id = getTracyCaptureId();
		if (capture_id == 0 || !announce(capture_id))
		{
			return 0;
		}
		const bool sent = sendSerialEvent(capture_id, type, [&](tracy::QueueItem& item)
		{
			Event& event = item.*member;
			tracy::MemWrite(&event.thread, tracy::GetThreadHandle());
			tracy::MemWrite(&event.id, id_);
			tracy::MemWrite(&event.time, tracy::Profiler::GetTime());
		});
		return sent ? capture_id : 0;
	}

	bool announce(uint64_t capture_id)
	{
		if (announced_capture_id_ == capture_id)
		{
			return true;
		}
		if (!sendSerialEvent(capture_id, tracy::QueueType::LockAnnounce, [&](tracy::QueueItem& item)
		{
			tracy::MemWrite(&item.lockAnnounce.id, id_);
			tracy::MemWrite(&item.lockAnnounce.time, tracy::Profiler::GetTime());
			tracy::MemWrite(&item.lockAnnounce.lckloc, reinterpret_cast<uint64_t>(&source_));
			tracy::MemWrite(&item.lockAnnounce.type, tracy::LockType::Lockable);
		}))
		{
			return false;
		}
		announced_capture_id_ = capture_id;
		return true;
	}

private:
	const tracy::SourceLocationData& source_;
	const uint32_t id_;
	std::mutex events_mutex_;
	uint64_t announced_capture_id_ = 0;
	// The profiled mutex is held when recording acquisition and release.
	uint64_t acquired_capture_id_ = 0;
};

// The memory mutex keeps the optional callstack, pool name and memory event together.
bool sendNamedMemoryEvent(uint64_t capture_id, const void* allocation, const char* pool, uint64_t size = 0, uint32_t callstack_depth = 0)
{
	if (capture_id == 0)
	{
		return false;
	}

	tracy::QueueType allocation_type = tracy::QueueType::MemAllocNamed;
	if (callstack_depth != 0 && tracy::has_callstack())
	{
		const int32_t depth = static_cast<int32_t>(std::min(callstack_depth, kMaxCallstackDepth));
		void* callstack = tracy::Callstack(depth);
		if (callstack)
		{
			if (!sendSerialEvent(capture_id, tracy::QueueType::CallstackSerial, [&](tracy::QueueItem& item)
			{
				tracy::MemWrite(&item.callstackFat.ptr, reinterpret_cast<uint64_t>(callstack));
			}))
			{
				tracy::tracy_free(callstack);
				return false;
			}
			allocation_type = tracy::QueueType::MemAllocCallstackNamed;
		}
	}

	if (!sendSerialEvent(capture_id, tracy::QueueType::MemNamePayload, [&](tracy::QueueItem& item)
	{
		tracy::MemWrite(&item.memName.name, reinterpret_cast<uint64_t>(pool));
	}))
	{
		return false;
	}

	if (size == 0)
	{
		return sendSerialEvent(capture_id, tracy::QueueType::MemFreeNamed, [&](tracy::QueueItem& item)
		{
			tracy::MemWrite(&item.memFree.time, tracy::Profiler::GetTime());
			tracy::MemWrite(&item.memFree.thread, tracy::GetThreadHandle());
			tracy::MemWrite(&item.memFree.ptr, reinterpret_cast<uint64_t>(allocation));
		});
	}
	return sendSerialEvent(capture_id, allocation_type, [&](tracy::QueueItem& item)
	{
		tracy::MemWrite(&item.memAlloc.time, tracy::Profiler::GetTime());
		tracy::MemWrite(&item.memAlloc.thread, tracy::GetThreadHandle());
		tracy::MemWrite(&item.memAlloc.ptr, reinterpret_cast<uint64_t>(allocation));
		std::memcpy(item.memAlloc.size, &size, sizeof(item.memAlloc.size));
	});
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
	if (!sendSerialEvent(calibration.capture_id, tracy::QueueType::GpuNewContext, [&](tracy::QueueItem& item)
	{
		tracy::MemWrite(&item.gpuNewContext.cpuTime, calibration.observer_ticks);
		tracy::MemWrite(&item.gpuNewContext.gpuTime, static_cast<int64_t>(calibration.gpu_ticks));
		tracy::MemWrite(&item.gpuNewContext.thread, uint32_t{0});
		tracy::MemWrite(&item.gpuNewContext.period, period);
		tracy::MemWrite(&item.gpuNewContext.context, context_id);
		tracy::MemWrite(&item.gpuNewContext.flags, tracy::GpuContextCalibration);
		tracy::MemWrite(&item.gpuNewContext.type, type);
	}) || !sendSerialEvent(calibration.capture_id, tracy::QueueType::GpuContextName, [&](tracy::QueueItem& item)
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
	if (sendSerialEvent(calibration.capture_id, tracy::QueueType::GpuCalibration, [&](tracy::QueueItem& item)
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

	CpuZone beginCpuZone(std::string_view name, const std::source_location& location, uint32_t callstack_depth) override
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
		const int32_t depth = static_cast<int32_t>(std::min(callstack_depth, kMaxCallstackDepth));
		const TracyCZoneCtx zone = ___tracy_emit_zone_begin_alloc_callstack(source, depth, 1);
		return zone.active ? CpuZone{ zone.connectionId, zone.id, true } : CpuZone{};
	}

	void setCpuZoneText(CpuZone zone, std::string_view text) override
	{
		if (zone.active && !text.empty())
		{
			TracyCZoneText((TracyCZoneCtx{ zone.id, 1, zone.capture_id }), text.data(), std::min(text.size(), kMaxTracyTextLength));
		}
	}

	void setCpuZoneValue(CpuZone zone, uint64_t value) override
	{
		TracyCZoneValue((TracyCZoneCtx{ zone.id, zone.active, zone.capture_id }), value);
	}

	void setCpuZoneColor(CpuZone zone, uint32_t rgb) override
	{
		TracyCZoneColor((TracyCZoneCtx{ zone.id, zone.active, zone.capture_id }), rgb);
	}

	void endCpuZone(CpuZone zone) override
	{
		if (zone.active)
		{
			___tracy_emit_zone_end({ zone.id, 1, zone.capture_id });
		}
	}

	void registerSectionCategory(uint16_t category, std::string_view name) override
	{
		if (!name.empty())
		{
			const std::lock_guard<std::mutex> lock(configuration_mutex_);
			if (section_categories_.insert(category).second)
			{
				TracySectionSetup(category, "%.*s", static_cast<int>(std::min(name.size(), kMaxTracyTextLength)), name.data());
			}
		}
	}

	Section beginSection(std::string_view name, uint16_t category) override
	{
		const uint64_t capture_id = getCaptureId();
		if (capture_id == 0 || name.empty())
		{
			return {};
		}

		const uint32_t id = TracySectionEnterCategory(category, "%.*s", static_cast<int>(std::min(name.size(), kMaxTracyTextLength)), name.data());
		return id != 0 && capture_id == getCaptureId() ? Section{ capture_id, id } : Section{};
	}

	void endSection(Section& section) override
	{
		if (section.id != 0 && section.capture_id == getCaptureId())
		{
			TracySectionLeave(section.id);
		}
		section = {};
	}

	std::unique_ptr<MutexProfile> createMutexProfile(const char* name, const std::source_location& location) override
	{
		const std::lock_guard<std::mutex> lock(configuration_mutex_);
		const auto key = std::make_tuple(std::string_view(name), std::string_view(location.file_name()), location.line());
		const tracy::SourceLocationData source{ nullptr, name, location.file_name(), location.line(), 0 };
		// Tracy may resolve the location after the mutex has been destroyed.
		const auto entry = mutex_sources_.try_emplace(key, source).first;
		return std::make_unique<TracyMutexProfile>(entry->second);
	}

	void recordGpuTimings(const GpuQueueTiming& queue, std::span<const GpuTimingSample> samples) override;
	void releaseGpuQueue(uint64_t queue_id) override;

	void recordMemoryAllocation(const char* pool, const void* allocation, uint64_t size, uint32_t callstack_depth) override;
	void recordMemoryFree(const void* allocation) override;

	void markFrame() override;
	void configurePlot(const char* name, EProfilePlotFormat format) override
	{
		const std::lock_guard<std::mutex> lock(configuration_mutex_);
		if (configured_plots_.insert(name).second)
		{
			TracyPlotConfig(name, translatePlotFormatToTracy(format), false, true, 0);
		}
	}

	void recordPlot(const char* name, int64_t value) override { TracyPlot(name, value); }
	void recordMessage(std::string_view message) override { TracyMessage(message.data(), message.size()); }

	void recordApplicationInfo(std::string_view info) override
	{
		if (!info.empty())
		{
			TracyAppInfo(info.data(), std::min(info.size(), kMaxTracyTextLength));
		}
	}

	void recordFrameImage(uint64_t capture_id, const void* pixels, uint16_t width, uint16_t height, uint8_t offset) override
	{
		if (capture_id != 0 && capture_id == getCaptureId())
		{
			FrameImage(pixels, width, height, offset, false);
		}
	}

	void registerParameters(std::initializer_list<Parameter> parameters, ParameterCallback callback) override
	{
		{
			const std::lock_guard<std::mutex> lock(parameters_mutex_);
			parameters_.assign(parameters);
			parameter_callback_ = callback;
			parameter_capture_id_.store(0, std::memory_order_relaxed);
		}
		const std::lock_guard<std::mutex> lock(parameter_dispatch_mutex_);
		parameter_target_ = this;
		TracyParameterRegister([](void*, uint32_t id, int32_t value)
		{
			const std::lock_guard<std::mutex> dispatch_lock(parameter_dispatch_mutex_);
			if (parameter_target_)
			{
				parameter_target_->applyParameter(id, value);
			}
		}, nullptr);
	}

	~TracyProfiler() override
	{
		const std::lock_guard<std::mutex> lock(parameter_dispatch_mutex_);
		parameter_target_ = nullptr;
	}

private:
	void applyParameter(uint32_t id, int32_t value);
	void announceParameters(uint64_t capture_id);
	uint64_t announceLiveMemory();

private:
	std::mutex gpu_contexts_mutex_;
	std::unordered_map<uint64_t, GpuQueueContext> gpu_contexts_;
	std::mutex memory_mutex_;
	std::unordered_map<const void*, MemoryAllocation> live_memory_;
	std::atomic<uint64_t> memory_capture_id_{0};
	std::mutex configuration_mutex_;
	std::unordered_set<const char*> configured_plots_;
	std::unordered_set<uint16_t> section_categories_;
	std::map<std::tuple<std::string_view, std::string_view, uint32_t>, tracy::SourceLocationData> mutex_sources_;
	std::mutex parameters_mutex_;
	std::vector<Parameter> parameters_;
	ParameterCallback parameter_callback_ = nullptr;
	std::atomic<uint64_t> parameter_capture_id_{0};
	inline static std::mutex parameter_dispatch_mutex_;
	inline static TracyProfiler* parameter_target_ = nullptr;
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
		const bool sent = begin ? sendSerialEvent(capture_id, tracy::QueueType::GpuZoneBeginAllocSrcLocSerial, [&](tracy::QueueItem& item)
		{
			const uint64_t location = tracy::Profiler::AllocSourceLocation(__LINE__, source.data(), source.size(),
				function.data(), function.size(), sample.name.data(), std::min(sample.name.size(), name_capacity));
			tracy::MemWrite(&item.gpuZoneBegin.cpuTime, sample.cpu_begin);
			tracy::MemWrite(&item.gpuZoneBegin.thread, sample.cpu_thread);
			tracy::MemWrite(&item.gpuZoneBegin.srcloc, location);
			tracy::MemWrite(&item.gpuZoneBegin.queryId, query);
			tracy::MemWrite(&item.gpuZoneBegin.context, context_id);
		}) : sendSerialEvent(capture_id, tracy::QueueType::GpuZoneEndSerial, [&](tracy::QueueItem& item)
		{
			tracy::MemWrite(&item.gpuZoneEnd.cpuTime, sample.cpu_end);
			tracy::MemWrite(&item.gpuZoneEnd.thread, sample.cpu_thread);
			tracy::MemWrite(&item.gpuZoneEnd.queryId, query);
			tracy::MemWrite(&item.gpuZoneEnd.context, context_id);
		});
		return sent && sendSerialEvent(capture_id, tracy::QueueType::GpuTime, [&](tracy::QueueItem& item)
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

void TracyProfiler::recordMemoryAllocation(const char* pool, const void* allocation, uint64_t size, uint32_t callstack_depth)
{
	// Tracy limits individual allocations to less than 2^47 bytes in its capture storage.
	constexpr uint64_t kMaxAllocationSize = (uint64_t{1} << 47) - 1;
	if (size == 0 || size > kMaxAllocationSize)
	{
		return;
	}

	const std::lock_guard<std::mutex> lock(memory_mutex_);
	const uint64_t capture_id = announceLiveMemory();
	if (live_memory_.emplace(allocation, MemoryAllocation{ pool, size }).second)
	{
		sendNamedMemoryEvent(capture_id, allocation, pool, size, callstack_depth);
	}
}


void TracyProfiler::recordMemoryFree(const void* allocation)
{
	const std::lock_guard<std::mutex> lock(memory_mutex_);
	const auto entry = live_memory_.find(allocation);
	if (entry == live_memory_.end())
	{
		return;
	}

	const uint64_t capture_id = announceLiveMemory();
	sendNamedMemoryEvent(capture_id, allocation, entry->second.pool);
	live_memory_.erase(entry);
}


void TracyProfiler::applyParameter(uint32_t id, int32_t value)
{
	ParameterCallback callback = nullptr;
	{
		const std::lock_guard<std::mutex> lock(parameters_mutex_);
		const auto parameter = std::ranges::find(parameters_, id, &Parameter::id);
		if (parameter == parameters_.end())
		{
			return;
		}
		if (parameter->type == EProfileParameterType::kBool)
		{
			value = value != 0;
			parameter->value = value;
		}
		else if (parameter->type == EProfileParameterType::kInt)
		{
			value = std::clamp(value, parameter->min_value, parameter->max_value);
			parameter->value = value;
		}
		callback = parameter_callback_;
	}
	callback(id, value);
}


void TracyProfiler::announceParameters(uint64_t capture_id)
{
	const std::lock_guard<std::mutex> lock(parameters_mutex_);
	if (capture_id == parameter_capture_id_.load(std::memory_order_relaxed))
	{
		return;
	}

	// Tracy's deferred setup packets retain their initial values. Send the current values once per connection.
	for (const Parameter& parameter : parameters_)
	{
		if (!sendSerialEvent(capture_id, tracy::QueueType::ParamSetup, [&](tracy::QueueItem& item)
		{
			tracy::MemWrite(&item.paramSetup.idx, parameter.id);
			tracy::MemWrite(&item.paramSetup.name, reinterpret_cast<uint64_t>(parameter.name));
			tracy::MemWrite(&item.paramSetup.type, translateParameterTypeToTracy(parameter.type));
			tracy::MemWrite(&item.paramSetup.val, parameter.value);
		}))
		{
			return;
		}
	}
	parameter_capture_id_.store(capture_id, std::memory_order_relaxed);
}


void TracyProfiler::markFrame()
{
	const uint64_t capture_id = getCaptureId();
	if (capture_id != 0 && capture_id != parameter_capture_id_.load(std::memory_order_relaxed))
	{
		announceParameters(capture_id);
	}
	if (capture_id != 0 && capture_id != memory_capture_id_.load(std::memory_order_relaxed))
	{
		const std::lock_guard<std::mutex> lock(memory_mutex_);
		announceLiveMemory();
	}
	FrameMark;
}


uint64_t TracyProfiler::announceLiveMemory()
{
	const uint64_t capture_id = getCaptureId();
	if (capture_id == 0 || capture_id == memory_capture_id_.load(std::memory_order_relaxed))
	{
		return capture_id;
	}

	// On-demand captures begin with the allocations already alive at connection time.
	for (const auto& [allocation, memory] : live_memory_)
	{
		if (!sendNamedMemoryEvent(capture_id, allocation, memory.pool, memory.size))
		{
			return 0;
		}
	}
	memory_capture_id_.store(capture_id, std::memory_order_relaxed);
	return capture_id;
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
