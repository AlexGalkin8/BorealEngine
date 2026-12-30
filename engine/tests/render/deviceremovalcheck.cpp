// Run in a standalone process. Remove only the idle D3D12 device created here.
#include "interface/d3d12/d3d12common.hpp"
#include "interface/d3d12/d3d12renderdevice.hpp"

#include <engine/render/interface/gpuresourcemanager.h>
#include <engine/render/interface/renderdevice.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>


namespace {

using namespace render;


struct Retirement
{
	bool& retired;
	~Retirement() { retired = true; }
};


bool checkQueue(IRenderDevice& device, QueueFence fence)
{
	const auto queue = fence.queue;
	if (device.isFenceComplete(fence) || device.waitForFence(fence))
	{
		std::fprintf(stderr, "Fence on queue %u completed after device removal.\n", static_cast<unsigned>(queue));
		return false;
	}
	// A same-queue join normally returns the input unchanged. It must still honor terminal failure.
	if (device.waitQueue(queue, fence).value != kInvalidFenceValue || device.executeCommandLists(queue).value != kInvalidFenceValue ||
		device.signalQueue(queue).value != kInvalidFenceValue || device.acquireCommandList(queue, "After removal"))
	{
		std::fprintf(stderr, "Queue %u still accepts work after device removal.\n", static_cast<unsigned>(queue));
		return false;
	}
	return true;
}


int run(bool threaded, std::string_view first)
{
	if (_putenv_s("BOREAL_GPU_SUBMISSION_THREAD", threaded ? "1" : "0") != 0) return 2;
	bool retired = false;
	auto device = IRenderDevice::create<ERenderAPI::kD3D12>({});
	if (!device) return 3;
	auto& backend = static_cast<D3D12RenderDevice&>(*device);
	if ((backend.submissionThread() != nullptr) != threaded) return 4;

	constexpr std::array queues{ ECommandListType::kDirect, ECommandListType::kCompute, ECommandListType::kCopy };
	std::array<QueueFence, queues.size()> fences;
	for (size_t index = 0; index < queues.size(); ++index)
	{
		const auto queue = queues[index];
		auto* list = device->acquireCommandList(queue, "Before removal");
		if (!list || !device->submitCommandList(*list)) return 5;
		fences[index] = device->executeCommandLists(queue);
		if (!fences[index].valid() || !device->waitForFence(fences[index]) || !device->isFenceComplete(fences[index])) return 6;
	}
	if (!device->waitGpuIdle() || !backend.flushSubmissions() || device->hasSubmissionFailure()) return 7;
	auto* recording = device->acquireCommandList(ECommandListType::kDirect, "Interrupted recording");
	if (!recording) return 8;

	ID3D12Device5* native = backend.getD3D12Device();
	native->RemoveDevice();
	const HRESULT reason = native->GetDeviceRemovedReason();
	std::printf("Device status 0x%08X, threaded %d, observer %s\n", static_cast<unsigned>(reason), threaded, first.data());
	if (SUCCEEDED(reason)) return 9;

	if (first == "--shutdown-first") device->waitForShutdown();
	else if (first == "--poll-first")
	{
		if (device->isFenceComplete(fences[1])) return 10;
	}
	else if (first == "--wait-first")
	{
		if (device->waitForFence(fences[2])) return 10;
	}
	else if (first == "--join-first")
	{
		if (device->waitQueue(queues[0], fences[0]).value != kInvalidFenceValue) return 10;
	}
	else if (first == "--empty-first")
	{
		if (device->executeCommandLists(queues[2]).value != kInvalidFenceValue) return 10;
	}
	else if (!device->hasSubmissionFailure()) return 10;

	// Check the first observer before another poll has a chance to latch the failure.
	auto& releases = device->getResourceManager().deferredReleases();
	if (releases.lastSubmission() != kInvalidFenceValue) return 11;
	releases.retire(std::make_unique<Retirement>(retired), releases.lastSubmission());
	releases.collect();
	if (retired) return 12;
	for (const auto& fence : fences)
	{
		if (!checkQueue(*device, fence)) return 13;
	}
	if (device->submitCommandList(*recording)) return 14;
	if (device->getResourceManager().createUniqueBuffer({ 256, 0, 0, EBufferUsage::kCopyUpload })) return 18;
	if (!device->hasSubmissionFailure() || device->waitGpuIdle()) return 15;
	for (int round = 0; round < 3; ++round)
	{
		device->waitForShutdown();
		if (!device->hasSubmissionFailure() || native->GetDeviceRemovedReason() != reason) return 16;
	}
	device.reset();
	return retired ? 0 : 17;
}

}  // namespace


int main(int argc, char** argv)
{
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	bool threaded = false;
	std::string_view first = "status";
	for (int index = 1; index < argc; ++index)
	{
		const std::string_view argument = argv[index];
		if (argument == "--threaded") threaded = true;
		else if (first == "status" && (argument == "--shutdown-first" || argument == "--poll-first" ||
			argument == "--wait-first" || argument == "--join-first" || argument == "--empty-first"))
		{
			first = argument;
		}
		else
		{
			std::fprintf(stderr, "Usage: deviceremovalcheck [--threaded] [--shutdown-first|--poll-first|--wait-first|--join-first|--empty-first]\n");
			return 1;
		}
	}

	const int result = run(threaded, first);
	if (result) std::fprintf(stderr, "Device removal check failed at step %d.\n", result);
	else std::puts("PASS removed device, stopped queues and repeated shutdown");
	return result;
}
