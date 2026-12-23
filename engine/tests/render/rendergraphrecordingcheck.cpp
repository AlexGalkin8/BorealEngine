#include "../../source/render/source/rendergraph/rendergraph.hpp"

#include <engine/core/jobs/jobmanager.h>
#include <engine/render/interface/renderdevice.h>

#include <array>
#include <cstdlib>
#include <string>


namespace {

using namespace render;


// The fourth pass can depend on any earlier member, including a non-adjacent
// producer. A negative producer leaves all four passes independent.
bool checkBatch(IRenderDevice& device, int producer, const std::array<bool, 4>& expected)
{
	RenderGraph graph;
	TransientResourcePool pool(device);
	GraphRecording report;
	FrameRecording recording(pool, &report);
	recording.beginDeclaration();
	ITexture::Desc desc{};
	desc.format = ETextureFormat::kRGBA8_Unorm;
	desc.render_target = true;
	desc.width = desc.height = 32;
	const auto token = graph.createValue("Dependency");
	std::array<bool, 4> workers{};
	for (int i = 0; i < 4; ++i)
	{
		const auto target = graph.createTexture("Target", desc);
		if (!graph.addPass(std::to_string(i), [&](RenderGraphBuilder& builder)
		{
			builder.allowParallelRecording();
			builder.write(target, EResourceState::kRenderTarget);
			if (producer == i) builder.write(token);
			if (producer >= 0 && i == 3) builder.read(token);
		}, [&, i, target](RenderGraphContext& context)
		{
			workers[i] = core::JobManager::isWorkerThread();
			context.commands.clearRenderTarget(context.getTexture(target), 0, 0, 0, 0);
		}) || !graph.markOutput(target)) return false;
	}

	if (!graph.executeFrame(recording)) return false;
	const auto fence = device.executeDirectCommandLists();
	pool.recordSubmission(fence);
	device.waitForDirectQueue(fence);
	if (workers != expected || !report.issues.empty() || report.nodes.size() != 4 || report.stats.state_requests != 4) return false;
	for (size_t i = 0; i < report.nodes.size(); ++i)
	{
		if (report.nodes[i].name != std::to_string(i)) return false;
	}
	return true;
}


bool checkRaster(IRenderDevice& device, size_t expected)
{
	RenderGraph graph;
	TransientResourcePool pool(device);
	GraphRecording report;
	FrameRecording recording(pool, &report);
	recording.beginDeclaration();
	ITexture::Desc desc{};
	desc.format = ETextureFormat::kRGBA8_Unorm;
	desc.render_target = true;
	desc.width = desc.height = 32;
	const auto target = graph.createTexture("Shared color", desc);
	std::array<ICommandList*, 4> lists{};
	std::array<bool, 4> valid{};
	if (!graph.addPass("Raster", [&](RenderGraphBuilder& builder)
	{
		builder.write(target, EResourceState::kRenderTarget);
		builder.splitRaster([] { return 4; });
	}, [&](RenderGraphContext& context)
	{
		auto& color = context.getTexture(target);
		context.commands.setRenderTarget(color);
		if (!context.list_index) context.commands.clearRenderTarget(color, 0, 0, 0, 0);
		lists.at(context.list_index) = &context.commands;
		valid.at(context.list_index) = context.list_count == expected && core::JobManager::isWorkerThread() == (context.list_index != 0);
	}) || !graph.markOutput(target) || !graph.executeFrame(recording)) return false;

	const auto fence = device.executeDirectCommandLists();
	pool.recordSubmission(fence);
	device.waitForDirectQueue(fence);
	if (!report.issues.empty() || report.nodes.size() != 1 || report.nodes[0].command_lists != expected) return false;
	for (size_t i = 0; i < lists.size(); ++i)
	{
		if (valid[i] != (i < expected)) return false;
		for (size_t j = 0; j < i; ++j)
			if (lists[i] && lists[i] == lists[j]) return false;
	}
	return true;
}

}  // namespace


int main()
{
	auto jobs = core::JobManager::create(3);
	if (!jobs) return 1;
	render::IRenderDevice::CreationDesc settings{};
	settings.pipeline_jobs = jobs.get();
	auto device = render::IRenderDevice::create<render::ERenderAPI::kD3D12>(settings);
	if (!device) return 2;
	_putenv_s("BOREAL_PARALLEL_RECORDING", "4");
	if (!checkRaster(*device, 4)) return 14;
	if (!checkBatch(*device, -1, { false, true, true, true })) return 3;
	for (int producer = 0; producer < 3; ++producer)
	{
		if (!checkBatch(*device, producer, { false, true, true, false })) return 4 + producer;
	}
	_putenv_s("BOREAL_PARALLEL_RECORDING", "2");
	if (!checkRaster(*device, 2)) return 12;
	if (!checkBatch(*device, -1, { false, true, false, true })) return 7;
	_putenv_s("BOREAL_PARALLEL_RECORDING", "off");
	if (!checkRaster(*device, 1)) return 11;
	if (!checkBatch(*device, -1, {})) return 8;
	return 0;
}
