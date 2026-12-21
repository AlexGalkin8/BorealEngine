#include "interface/deferredreleasequeue.h"
#include "interface/renderdevice.h"


namespace render {

void DeferredReleaseQueue::recordSubmission(FenceValue fence)
{
	auto previous = last_submission_.load();
	while (previous < fence && !last_submission_.compare_exchange_weak(previous, fence))
	{}
}


bool DeferredReleaseQueue::complete(FenceValue fence) const
{
	return fence == 0 || device_.isDirectQueueComplete(fence);
}


void DeferredReleaseQueue::collect()
{
	while (!batches_.empty() && complete(batches_.begin()->first))
	{
		// Unlink before destroying owners that may release other resources.
		auto batch = batches_.extract(batches_.begin());
	}
}


void DeferredReleaseQueue::drainAfterIdle()
{
	while (!batches_.empty())
	{
		auto batch = batches_.extract(batches_.begin());
	}
}

}  // namespace render
