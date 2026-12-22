#pragma once

#include "interface/renderdevice.h"

#include <utility>
#include <vector>


namespace render {

// For resources referenced by lists still being recorded. Keep the queue local to the
// owner so backend handles are released before their tracing context is destroyed.
template<class Owner>
class SubmissionRetirement final
{
public:
	void retire(Owner owner)
	{
		if (owner)
		{
			entries_.push_back({ std::move(owner) });
		}
	}

	void recordSubmission(IRenderDevice& device, FenceValue fence)
	{
		if (fence)
		{
			last_fence_ = fence;
		}
		std::erase_if(entries_, [&](Entry& entry)
		{
			if (!entry.fence && fence)
			{
				entry.fence = fence;
				entry.owner->markRetired(fence);
			}
			return entry.fence && device.isDirectQueueComplete(entry.fence);
		});
	}

	FenceValue lastSubmission() const { return last_fence_; }

private:
	struct Entry
	{
		Owner owner;
		FenceValue fence = 0;
	};

	std::vector<Entry> entries_;
	FenceValue last_fence_ = 0;
};

}  // namespace render
