#include "radeonrayscompaction.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "pipelinestatemanager.hpp"
#include "radeonraysresources.hpp"

#include <engine/render/debug/gpuprofiler.h>


namespace render {

RadeonRaysCompaction::RadeonRaysCompaction(IPipelineStateManager& pipeline_state_manager, RadeonRaysResources& buffers)
	: pipeline_state_manager_(pipeline_state_manager)
	, buffers_(buffers)
{
}


bool RadeonRaysCompaction::prepareIndices(uint32_t count)
{
	if (!indices_pipeline_ && beginPipelineAttempt(indices_revision_))
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "raytracing/ray_compaction";
		desc.shader_state.addDefine(L"RAY_COMPACT_INDICES", L"1");
		desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
		desc.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
		desc.resource_layout_state[2] = RootParameter::makeUAVDescriptor(1);
		desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(0, 2);
		indices_pipeline_ = pipeline_state_manager_.createPipelineState(desc);
	}
	return indices_pipeline_ && buffers_.reserveActiveIndices(count);
}


void RadeonRaysCompaction::compactIndices(D3D12CommandList& commands, IBuffer& rays, IBuffer& hits, uint32_t count,
	size_t ray_offset, size_t hit_offset, bool closest_hit)
{
	PROFILE_GPU(commands, "Compact active ray indices");
	using State = EResourceState;
	IBuffer& indices = *buffers_.getCompaction().indices;
	commands.transitionBuffer(indices, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
	commands.setPipelineState(*indices_pipeline_);
	auto* native = commands.getD3D12CommandList();
	native->SetComputeRootShaderResourceView(0, getBufferGpuAddress(rays) + ray_offset);
	native->SetComputeRootUnorderedAccessView(1, getBufferGpuAddress(hits) + hit_offset);
	native->SetComputeRootUnorderedAccessView(2, getBufferGpuAddress(indices));
	const uint32_t reset[] = { 0, 0 };
	commands.setComputeRoot32BitConstants(3, 2, reset);
	commands.dispatch(1, 1, 1);
	commands.bufferUavBarrier(indices);
	const uint32_t constants[] = { count, closest_hit ? 1u : 0u };
	commands.setComputeRoot32BitConstants(3, 2, constants);
	commands.dispatch((count + 127) / 128, 1, 1);
	commands.transitionBuffer(indices, State::kUnorderedAccess, State::kShaderResourceIndirectArgument);
	commands.transitionBuffer(rays, State::kShaderResource, State::kUnorderedAccess);
}


bool RadeonRaysCompaction::prepare(uint32_t ray_count)
{
	if ((!compaction_pipeline_ || !scatter_pipeline_) && beginPipelineAttempt(packed_revision_))
	{
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = "raytracing/ray_compaction";
		desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
		desc.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
		desc.resource_layout_state[2] = RootParameter::makeUAVDescriptor(1);
		desc.resource_layout_state[3] = RootParameter::makeUAVDescriptor(2);
		desc.resource_layout_state[4] = RootParameter::makeConstants32Bits(0, 2);
		if (!compaction_pipeline_) compaction_pipeline_ = pipeline_state_manager_.createPipelineState(desc);
		desc.shader_state.addDefine(L"RAY_COMPACT_SCATTER", L"1");
		desc.resource_layout_state = {};
		desc.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
		desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(1);
		desc.resource_layout_state[2] = RootParameter::makeUAVDescriptor(0);
		desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(0, 2);
		if (!scatter_pipeline_) scatter_pipeline_ = pipeline_state_manager_.createPipelineState(desc);
	}
	return compaction_pipeline_ && scatter_pipeline_ && buffers_.reserveCompaction(ray_count);
}


void RadeonRaysCompaction::compactRays(D3D12CommandList& commands, IBuffer& rays, uint32_t count, size_t ray_offset)
{
	PROFILE_GPU(commands, "Compact active rays");
	using State = EResourceState;
	const auto& compaction = buffers_.getCompaction();
	for (IBuffer* buffer : compaction.all())
	{
		commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
	}
	commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
	commands.setPipelineState(*compaction_pipeline_);
	auto* native = commands.getD3D12CommandList();
	native->SetComputeRootShaderResourceView(0, getBufferGpuAddress(rays) + ray_offset);
	native->SetComputeRootUnorderedAccessView(1, getBufferGpuAddress(*compaction.rays));
	native->SetComputeRootUnorderedAccessView(2, getBufferGpuAddress(*compaction.indices));
	native->SetComputeRootUnorderedAccessView(3, getBufferGpuAddress(*compaction.count));
	const uint32_t reset[] = { 0, 0 };
	commands.setComputeRoot32BitConstants(4, 2, reset);
	commands.dispatch(1, 1, 1);
	commands.bufferUavBarrier(*compaction.count);
	const uint32_t constants[] = { count, 0 };
	commands.setComputeRoot32BitConstants(4, 2, constants);
	commands.dispatch((count + 127) / 128, 1, 1);
	commands.bufferUavBarrier(*compaction.count);
	commands.bufferUavBarrier(*compaction.rays);
	commands.transitionBuffer(rays, State::kShaderResource, State::kUnorderedAccess);
}


void RadeonRaysCompaction::scatterHits(D3D12CommandList& commands, IBuffer& hits, uint32_t count, size_t hit_offset, bool closest_hit, bool traced)
{
	PROFILE_GPU(commands, "Scatter compacted hits");
	using State = EResourceState;
	const auto& compaction = buffers_.getCompaction();
	commands.transitionBuffer(*compaction.indices, State::kUnorderedAccess, State::kShaderResource);
	commands.transitionBuffer(*compaction.hits, State::kUnorderedAccess, State::kShaderResource);
	if (traced)
	{
		commands.setPipelineState(*scatter_pipeline_);
		auto* native = commands.getD3D12CommandList();
		native->SetComputeRootShaderResourceView(0, getBufferGpuAddress(*compaction.indices));
		native->SetComputeRootShaderResourceView(1, getBufferGpuAddress(*compaction.hits));
		native->SetComputeRootUnorderedAccessView(2, getBufferGpuAddress(hits) + hit_offset);
		const uint32_t constants[] = { count, closest_hit ? 1u : 0u };
		commands.setComputeRoot32BitConstants(3, 2, constants);
		commands.dispatch((count + 127) / 128, 1, 1);
	}
	commands.transitionBuffer(*compaction.indices, State::kShaderResource, State::kCommon);
	commands.transitionBuffer(*compaction.hits, State::kShaderResource, State::kCommon);
	commands.transitionBuffer(*compaction.rays, State::kUnorderedAccess, State::kCommon);
	// Shared traversal reads a packed count as an SRV. SDK traversal consumes a UAV.
	commands.requireBufferState(*compaction.count, State::kCommon);
}


bool RadeonRaysCompaction::beginPipelineAttempt(uint64_t& attempted_revision) const
{
	// A failed first compile has no registered PSO. Retry once after a successful manual reload.
#ifndef BOREAL_DEPLOY
	const uint64_t revision = pipeline_state_manager_.getShaderReloadRevision();
#else
	constexpr uint64_t revision = 0;
#endif
	if (attempted_revision == revision) return false;
	attempted_revision = revision;
	return true;
}

}  // namespace render
