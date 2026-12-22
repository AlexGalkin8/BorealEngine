#pragma once

#include "common.h"

#include <atomic>
#include <map>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>


namespace render {
class IRenderDevice;


// Render-thread ownership. Only recordSubmission may run on another thread.
// Retire after submitting all direct lists that reference the object.
class DeferredReleaseQueue final
{
public:
	explicit DeferredReleaseQueue(IRenderDevice& device)
		: device_(device)
	{}

	void recordSubmission(FenceValue fence);
	FenceValue lastSubmission() const { return last_submission_.load(); }

	template<class T, class Deleter>
	void retire(std::unique_ptr<T, Deleter> owner, FenceValue last_use)
	{
		if (owner && !complete(last_use))
		{
			if constexpr (std::is_convertible_v<T*, internal::IResource*>)
			{
				owner->markRetired(last_use);
			}
			// Preserve the original deleter, including resource manager registration.
			batches_[last_use].emplace_back(std::move(owner));
		}
	}

	void collect();
	void drainAfterIdle();

private:
	bool complete(FenceValue fence) const;

	IRenderDevice& device_;
	std::atomic<FenceValue> last_submission_ = 0;
	std::map<FenceValue, std::vector<std::shared_ptr<void>>> batches_;
};

}  // namespace render
