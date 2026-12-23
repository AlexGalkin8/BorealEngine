#pragma once

#include <atomic>
#include <cstdint>


namespace core {

using FrameId = uint64_t;

// One engine iteration, including work handed off to the render thread. Zero means unframed work.
class FrameDiagnostics final
{
public:
	explicit FrameDiagnostics(FrameId id = 0)
		: previous_(current_)
	{
		current_ = id ? id : allocate();
	}

	~FrameDiagnostics() { current_ = previous_; }

	FrameDiagnostics(const FrameDiagnostics&) = delete;
	FrameDiagnostics& operator=(const FrameDiagnostics&) = delete;

	static FrameId current() { return current_; }
	static FrameId currentOrNext() { return current_ ? current_ : allocate(); }

private:
	static FrameId allocate() { return next_.fetch_add(1, std::memory_order_relaxed); }

	inline static std::atomic<FrameId> next_{1};
	inline static thread_local FrameId current_ = 0;
	FrameId previous_;
};

}  // namespace core
