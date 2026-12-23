#include "radeonrayssorting.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "pipelinestatemanager.hpp"
#include "radeonraysresources.hpp"

#include <engine/render/debug/gpuprofiler.h>

#include <algorithm>


namespace render {

namespace {

struct RaySortingConstants
{
	uint32_t ray_count;
	uint32_t bucket_count;
	uint32_t padding0[2];
	math::Vector3 bounds_min;
	float padding1;
	math::Vector3 inv_bounds_size;
	float padding2;
};

static_assert(sizeof(RaySortingConstants) == 12 * sizeof(uint32_t));

}  // namespace


RadeonRaysSorting::RadeonRaysSorting(IPipelineStateManager& pipeline_state_manager, RadeonRaysResources& buffers)
	: pipeline_state_manager_(pipeline_state_manager)
	, buffers_(buffers)
{
}


bool RadeonRaysSorting::prepare()
{
	if (!pipeline_attempted_)
	{
		pipeline_attempted_ = true;
		ComputePipelineDesc histogram{};
		histogram.shader_state.shader_name = "raytracing/ray_sorting";
		histogram.shader_state.addDefine(L"RAY_SORT_HISTOGRAM", L"1");
		histogram.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
		histogram.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
		histogram.resource_layout_state[2] = RootParameter::makeConstants32Bits(0, sizeof(RaySortingConstants) / sizeof(uint32_t));
		histogram_pipeline_ = pipeline_state_manager_.createPipelineState(histogram);
		ComputePipelineDesc prefix{};
		prefix.shader_state.shader_name = "raytracing/ray_sorting";
		prefix.shader_state.addDefine(L"RAY_SORT_PREFIX", L"1");
		prefix.resource_layout_state[0] = RootParameter::makeUAVDescriptor(0);
		prefix.resource_layout_state[1] = RootParameter::makeUAVDescriptor(1);
		prefix.resource_layout_state[2] = RootParameter::makeConstants32Bits(0, sizeof(RaySortingConstants) / sizeof(uint32_t));
		prefix_pipeline_ = pipeline_state_manager_.createPipelineState(prefix);
		ComputePipelineDesc pack{};
		pack.shader_state.shader_name = "raytracing/ray_sorting";
		pack.resource_layout_state[0] = RootParameter::makeSRVDescriptor(0);
		pack.resource_layout_state[1] = RootParameter::makeUAVDescriptor(0);
		pack.resource_layout_state[2] = RootParameter::makeUAVDescriptor(1);
		pack.resource_layout_state[3] = RootParameter::makeUAVDescriptor(2);
		pack.resource_layout_state[4] = RootParameter::makeConstants32Bits(0, sizeof(RaySortingConstants) / sizeof(uint32_t));
		pack_pipeline_ = pipeline_state_manager_.createPipelineState(pack);
	}
	return histogram_pipeline_ && prefix_pipeline_ && pack_pipeline_ && buffers_.reserveSorting();
}


void RadeonRaysSorting::sortRays(D3D12CommandList& commands, IBuffer& rays, uint32_t count, size_t ray_offset)
{
	PROFILE_GPU(commands, "Sort active primary rays");
	using State = EResourceState;
	constexpr uint32_t bucket_count = RadeonRaysResources::kSpatialRayBuckets;
	const auto& compaction = buffers_.getCompaction();
	IBuffer& sort_buckets = buffers_.getSortBuckets();
	const math::Vector3 bounds_min = bounds_.min;
	const math::Vector3 extent = bounds_.size();
	const math::Vector3 inv_extent{ 1.0f / std::max(extent.x, 1e-4f), 1.0f / std::max(extent.y, 1e-4f), 1.0f / std::max(extent.z, 1e-4f) };
	RaySortingConstants constants{ count, bucket_count, {}, bounds_min, 0.0f, inv_extent, 0.0f };
	constexpr uint32_t kConstants = sizeof(RaySortingConstants) / sizeof(uint32_t);
	for (IBuffer* buffer : compaction.all())
	{
		commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
	}
	commands.transitionBuffer(sort_buckets, State::kCommon, State::kUnorderedAccess);
	commands.transitionBuffer(rays, State::kUnorderedAccess, State::kShaderResource);
	auto* native = commands.getD3D12CommandList();
	{
		PROFILE_GPU(commands, "Ray bucket histogram");
		commands.setPipelineState(*histogram_pipeline_);
		native->SetComputeRootShaderResourceView(0, getBufferGpuAddress(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(1, getBufferGpuAddress(sort_buckets));
		constants.ray_count = 0;
		commands.setComputeRoot32BitConstants(2, kConstants, &constants);
		commands.dispatch((bucket_count + 127) / 128, 1, 1);
		commands.bufferUavBarrier(sort_buckets);
		constants.ray_count = count;
		commands.setComputeRoot32BitConstants(2, kConstants, &constants);
		commands.dispatch((count + 127) / 128, 1, 1);
		commands.bufferUavBarrier(sort_buckets);
	}
	{
		PROFILE_GPU(commands, "Ray bucket prefix sum");
		commands.setPipelineState(*prefix_pipeline_);
		native->SetComputeRootUnorderedAccessView(0, getBufferGpuAddress(sort_buckets));
		native->SetComputeRootUnorderedAccessView(1, getBufferGpuAddress(*compaction.count));
		commands.setComputeRoot32BitConstants(2, kConstants, &constants);
		commands.dispatch(1, 1, 1);
		commands.bufferUavBarrier(sort_buckets);
		commands.bufferUavBarrier(*compaction.count);
	}
	{
		PROFILE_GPU(commands, "Pack sorted primary rays");
		commands.setPipelineState(*pack_pipeline_);
		native->SetComputeRootShaderResourceView(0, getBufferGpuAddress(rays) + ray_offset);
		native->SetComputeRootUnorderedAccessView(1, getBufferGpuAddress(sort_buckets));
		native->SetComputeRootUnorderedAccessView(2, getBufferGpuAddress(*compaction.rays));
		native->SetComputeRootUnorderedAccessView(3, getBufferGpuAddress(*compaction.indices));
		commands.setComputeRoot32BitConstants(4, kConstants, &constants);
		commands.dispatch((count + 127) / 128, 1, 1);
		commands.bufferUavBarrier(*compaction.rays);
	}
	commands.transitionBuffer(sort_buckets, State::kUnorderedAccess, State::kCommon);
	commands.transitionBuffer(rays, State::kShaderResource, State::kUnorderedAccess);
}

}  // namespace render
