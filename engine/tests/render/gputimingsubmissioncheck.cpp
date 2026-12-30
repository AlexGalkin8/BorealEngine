// CPU only. Link gpucommandlistprofiler.cpp with BOREAL_PROFILING enabled.
#include "debug/gpucommandlistprofiler.hpp"
#include <engine/core/utility/profiler.h>

#include <memory>
#include <type_traits>
#include <utility>


int main()
{
	using render::GpuTimingSubmission;
	static_assert(!std::is_copy_constructible_v<GpuTimingSubmission>);
	static_assert(std::is_nothrow_move_constructible_v<GpuTimingSubmission>);

	const auto frame = std::make_shared<core::GpuFrameDiagnostics>(41);
	GpuTimingSubmission failed;
	GpuTimingSubmission valid;
	failed.submit(frame);
	valid.submit(frame);
	if (frame->tryRead()) return 1;
	{
		// A failed Map retires this list without publishing a zero-duration sample.
		const GpuTimingSubmission readback = std::move(failed);
		if (failed.frame() || readback.frame() != frame.get()) return 2;
	}
	if (frame->tryRead()) return 3;

	// Reuse the failed list while the previous frame still has a pending sibling.
	const auto next = std::make_shared<core::GpuFrameDiagnostics>(42);
	failed.submit(next);
	{
		const GpuTimingSubmission readback = std::move(valid);
		if (readback.frame() != frame.get() || frame->tryRead()) return 4;
		readback.frame()->record("Valid", 2.5, 1);
	}
	const auto* sample = frame->tryRead();
	if (!sample || sample->gpu.size() != 1 || sample->gpu.at("Valid").statistics.getLatest() != 2.5f || next->tryRead()) return 5;
	{
		const GpuTimingSubmission readback = std::move(failed);
		if (readback.frame() != next.get()) return 6;
	}
	if (!next->tryRead() || !next->tryRead()->gpu.empty()) return 7;

	// A list with no local frame and destruction of an uncollected submission are both safe.
	failed.submit(nullptr);
	{
		GpuTimingSubmission abandoned;
		abandoned.submit(next);
		if (next->tryRead()) return 8;
	}
	if (!next->tryRead() || !frame->tryRead() || next.use_count() != 1 || frame.use_count() != 1) return 9;
	return 0;
}
