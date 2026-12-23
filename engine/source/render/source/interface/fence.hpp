#pragma once

#include "interface/common.h"

#include <atomic>
#include <memory>


namespace render {
class IRenderDevice;
}  // namespace render


namespace render {

class IFence : public internal::RenderObject
{
public:
	template<ERenderAPI render_api>
	static std::unique_ptr<IFence> create(IRenderDevice& render_device);

	FenceValue getNextSignalValue() const { return next_signal_value_.load(); }

	virtual FenceValue getCompletedValue() const = 0;

	virtual FenceValue signalOnCpu() = 0;

	virtual bool waitValueOnCpu(FenceValue value) = 0;

	virtual ~IFence();

protected:
	IFence();

protected:
	std::atomic<FenceValue> next_signal_value_;
};

}  // namespace render
