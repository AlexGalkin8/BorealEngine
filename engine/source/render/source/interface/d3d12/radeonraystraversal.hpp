#pragma once

#include "radeonraystlas.hpp"

#include <array>
#include <cstddef>
#include <cstdint>


namespace render {

class IPipelineStateManager;


class RadeonRaysTraversal final
{
public:
	// Per-dispatch bindings stay alive across ray compaction, traversal and hit scatter.
	struct Dispatch
	{
		D3D12CommandList& commands;
		IBuffer& geometry;
		IBuffer& rays;
		IBuffer& hits;
		IBuffer& scratch;
		IBuffer* active_count;
		uint32_t count;
		size_t ray_offset;
		size_t hit_offset;
		bool closest_hit;
		const RadeonRaysTLAS::Scene* scene;
		D3D12WideBvh* wide;
		bool indexed;

		IPipelineState* shared_pipeline = nullptr;
		RadeonRaysStats* counters = nullptr;
		RadeonRaysContext::Trace bindings{};
	};

	RadeonRaysTraversal(IPipelineStateManager& pipeline_state_manager, RadeonRaysContext& sdk);
	bool prepareSharedTracePipelines(bool world_only);
	bool prepare(Dispatch& trace);
	bool execute(const Dispatch& trace) const;

private:
	IPipelineState* prepareSharedWideTrace(bool closest_hit, bool indirect, bool world_only, bool sample_traversal);
	void dispatchSharedWideTrace(const Dispatch& trace) const;

	IPipelineStateManager& pipeline_state_manager_;
	RadeonRaysContext& sdk_;
	std::array<IPipelineState*, 16> shared_wide_trace_pipelines_{};
};


}  // namespace render
