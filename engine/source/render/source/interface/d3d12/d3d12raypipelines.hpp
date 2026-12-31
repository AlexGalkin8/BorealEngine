#pragma once

#include "interface/pipelinestatedesc.hpp"

#include <cstdint>
#include <optional>
#include <string>


namespace render {

class IPipelineState;


// SurfaceUpdate contains three row vectors followed by the draw and dispatch range.
inline constexpr uint32_t kRaySurfaceTransformWords = 12;
inline constexpr uint32_t kRaySurfaceRangeWords = 5;

inline ComputePipelineDesc makeRaySurfaceUpdateDesc()
{
	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "raytracing/bvh/radeon_surface_update";
	desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, kRaySurfaceTransformWords + kRaySurfaceRangeWords);
	desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
	desc.resource_layout_state[2] = RootParameter::makeSRVDescriptor(1);
	desc.resource_layout_state[3] = RootParameter::makeUAVDescriptor(0);
	desc.resource_layout_state[4] = RootParameter::makeUAVDescriptor(1);
	return desc;
}


inline ComputePipelineDesc makeDxrQueryDesc(bool closest)
{
	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "raytracing/traversal/dxr_trace";
	if (!closest) desc.shader_state.addDefine(L"RAY_TRACE_ANY", L"1");
	desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 4);
	desc.resource_layout_state[1] = RootParameter::makeSRVDescriptor(0);
	desc.resource_layout_state[2] = RootParameter::makeUAVDescriptor(0);
	desc.resource_layout_state[3] = RootParameter::makeUAVDescriptor(1);
	if (closest)
	{
		desc.resource_layout_state[4] = RootParameter::makeSRVDescriptor(1);
		desc.resource_layout_state[5] = RootParameter::makeSRVDescriptor(2);
	}
	return desc;
}


// The pipeline manager owns the states. A partial set must never reach the tracer.
struct D3D12DxrPipelines
{
	IPipelineState& visibility;
	IPipelineState& closest_hit;
	IPipelineState& surface_update;
};


template<typename PipelineManager>
std::optional<D3D12DxrPipelines> createDxrPipelines(PipelineManager& pipelines, std::string& failure)
{
	auto* visibility = pipelines.createPipelineState(makeDxrQueryDesc(false));
	if (!visibility)
	{
		failure = "DXR visibility pipeline creation failed";
		return std::nullopt;
	}

	auto* closest = pipelines.createPipelineState(makeDxrQueryDesc(true));
	if (!closest)
	{
		failure = "DXR closest-hit pipeline creation failed";
		return std::nullopt;
	}

	auto* update = pipelines.createPipelineState(makeRaySurfaceUpdateDesc());
	if (!update)
	{
		failure = "DXR surface update pipeline creation failed";
		return std::nullopt;
	}

	failure.clear();
	return D3D12DxrPipelines{ *visibility, *closest, *update };
}

}  // namespace render
