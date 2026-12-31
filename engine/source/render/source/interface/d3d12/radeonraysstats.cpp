#include "radeonraysstats.hpp"

#ifndef BOREAL_DEPLOY
#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12renderdevice.hpp"
#include "pipelinestatemanager.hpp"

#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/interface/raytracing.h>


namespace render {

namespace {

constexpr uint32_t kRayStageCount = static_cast<uint32_t>(ERayTraceStage::kCount);
using TraceGpuCounts = std::array<std::array<uint32_t, 4>, kRayStageCount + 2>;

}  // namespace


RadeonRaysStats::RadeonRaysStats(D3D12RenderDevice& device)
	: device_(device)
{
}


void RadeonRaysStats::collectStats()
{
	for (auto& readback : readbacks_)
	{
		if (readback.fence == 0 || !device_.isDirectQueueComplete(readback.fence))
		{
			continue;
		}
		if (readback.stats.frame != 0 && (!latest_ || latest_->frame < readback.stats.frame))
		{
			TraceGpuCounts counts{};
			if (readback.buffer->read(counts.data(), sizeof(counts)))
			{
				for (uint32_t index = 0; index < kRayStageCount; ++index)
				{
					readback.stats.stages[index].valid = counts[index][0];
					readback.stats.stages[index].hits = counts[index][1];
					readback.stats.stages[index].csm_resolved = counts[index][3];
				}
				const auto& closest = counts[kRayStageCount];
				const auto& any = counts[kRayStageCount + 1];
				readback.stats.closest = { closest[0], closest[1], closest[2], closest[3] };
				readback.stats.any = { any[0], any[1], any[2], any[3] };
				latest_ = readback.stats;
			}
		}
		readback.fence = 0;
	}
}


void RadeonRaysStats::beginFrame(bool enabled, uint64_t frame, bool sample_traversal)
{
	sample_traversal_ = enabled && sample_traversal;
	if (!enabled)
	{
		latest_.reset();
		for (auto& readback : readbacks_)
		{
			readback.stats.frame = 0;
		}
		return;
	}

	collectStats();
	if (!pipeline_attempted_)
	{
		pipeline_attempted_ = true;
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "raytracing/ray_trace_stats";
		desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
		desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(1);
		desc.resource_layout_state[2] = RootParameter::makeSRVDescriptor(2);
		desc.resource_layout_state[3] = RootParameter::makeUAVDescriptor(0);
		desc.resource_layout_state[4] = RootParameter::makeConstants32Bits(0, 5);
		pipeline_ = device_.getPipelineStateManager().createPipelineState(desc);
	}
	if (!pipeline_)
	{
		return;
	}
	auto& resources = device_.getResourceManager();
	if (!counters_)
	{
		counters_ = resources.createUniqueBuffer({ sizeof(TraceGpuCounts), 0, sizeof(TraceGpuCounts::value_type),
			EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess }, EGpuMemoryGroup::kRayTracing);
	}
	if (!counters_)
	{
		return;
	}
	for (auto& readback : readbacks_)
	{
		if (readback.fence != 0)
		{
			continue;
		}
		if (!readback.buffer)
		{
			readback.buffer = resources.createUniqueBuffer({ sizeof(TraceGpuCounts), 0, 0, EBufferUsage::kCpuRead }, EGpuMemoryGroup::kRayTracing);
		}
		if (readback.buffer)
		{
			readback.stats = { frame };
			active_ = &readback;
			break;
		}
	}
}


bool RadeonRaysStats::prepareTrace(D3D12CommandList& commands)
{
	if (!active_)
	{
		return false;
	}
	if (!written_)
	{
		const TraceGpuCounts zero{};
		if (!commands.uploadBuffer(*counters_, zero.data(), sizeof(zero)))
		{
			active_ = nullptr;
			return false;
		}
		written_ = true;
	}
	// Counters can decay to COMMON between primary and secondary trace batches.
	commands.requireBufferState(*counters_, EResourceState::kUnorderedAccess);
	return sample_traversal_;
}



void RadeonRaysStats::bindTraversalCounters(D3D12CommandList& commands, uint32_t root_index)
{
	commands.bufferUavBarrier(*counters_);
	const auto address = getBufferGpuAddress(*counters_) + kRayStageCount * sizeof(TraceGpuCounts::value_type);
	commands.getD3D12CommandList()->SetComputeRootUnorderedAccessView(root_index, address);
}


void RadeonRaysStats::countBatch(D3D12CommandList& commands, const RayTraceBatch& batch, bool closest_hit)
{
	const uint32_t first_count = batch.ray_count - batch.second_ray_count;
	countRays(commands, batch.rays, batch.hits, first_count, closest_hit, batch.stage, batch.first_ray, batch.csm_results);
	countRays(commands, batch.rays, batch.hits, batch.second_ray_count, closest_hit, batch.second_stage, batch.first_ray + first_count, nullptr);
}


void RadeonRaysStats::countRays(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t count, bool closest_hit,
	ERayTraceStage stage, uint32_t first_ray, IBuffer* csm_results)
{
	if (!active_ || count == 0)
	{
		return;
	}

	PROFILE_GPU(commands, "Ray trace counters");
	using State = EResourceState;
	commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
	commands.transitionBuffer(hits, State::kUnorderedAccess, State::kShaderResource);
	if (csm_results)
	{
		commands.transitionBuffer(*csm_results, State::kCommon, State::kShaderResource);
	}
	commands.setPipelineState(*pipeline_);
	auto* native = commands.getD3D12CommandList();
	native->SetComputeRootShaderResourceView(0, getBufferGpuAddress(rays));
	native->SetComputeRootShaderResourceView(1, getBufferGpuAddress(hits));
	native->SetComputeRootUnorderedAccessView(3, getBufferGpuAddress(*counters_));
	native->SetComputeRootShaderResourceView(2, getBufferGpuAddress(csm_results ? *csm_results : rays));

	commands.bufferUavBarrier(*counters_);
	const auto row = static_cast<uint32_t>(stage);
	const uint32_t constants[] = { count, row, closest_hit ? 1u : 0u, csm_results ? 1u : 0u, first_ray };
	commands.setComputeRoot32BitConstants(4, 5, constants);
	commands.dispatch((count + 1023) / 1024, 1, 1);
	active_->stats.stages[row].submitted += count;

	commands.transitionBuffer(rays, State::kShaderResource, State::kUnorderedAccess);
	commands.transitionBuffer(hits, State::kShaderResource, State::kUnorderedAccess);
	if (csm_results)
	{
		commands.transitionBuffer(*csm_results, State::kShaderResource, State::kCommon);
	}
}


void RadeonRaysStats::finishFrame()
{
	if (!written_)
	{
		if (active_)
		{
			active_ = nullptr;
			latest_.reset();
			for (auto& readback : readbacks_)
			{
				readback.stats.frame = 0;
			}
		}
		return;
	}

	using State = EResourceState;
	written_ = false;
	auto* commands = device_.acquireCommandList(ECommandListType::kDirect, "Read back ray trace counters");
	if (commands)
	{
		commands->requireBufferState(*counters_, State::kCopySrc);
		commands->copyBufferToReadback(*counters_, *active_->buffer, sizeof(TraceGpuCounts));
		commands->transitionBuffer(*counters_, State::kCopySrc, State::kCommon);
		if (device_.submitCommandList(*commands)) return;
	}
	active_->stats.frame = 0;
	active_ = nullptr;
}


void RadeonRaysStats::recordSubmission(FenceValue fence)
{
	if (active_)
	{
		active_->fence = fence;
		active_ = nullptr;
	}
}


BvhMemoryStats RadeonRaysStats::getBufferMemory(const IBuffer& buffer) const
{
	return { buffer.getDesc().size, static_cast<const D3D12Buffer&>(buffer).getAllocationSize() };
}

}  // namespace render
#endif
