#pragma once

#include "../../source/engine/source/debug/passcontrols.hpp"
#include "../../source/render/source/interface/raytracingselection.hpp"

#include <engine/render/renderer.h>

#include <cstdio>
#include <stdexcept>
#include <string>


namespace render::test {

inline void checkTracingSelection(const RayTracingSelection& selection, bool traced)
{
	using Backend = ERayTracingBackend;
	using Request = ERayTracingRequest;
	if (selection.requested == Request::kDxr && selection.active != Backend::kDxr)
		throw std::runtime_error("Strict DXR not active");
	if (selection.requested == Request::kSoftware && selection.active == Backend::kDxr)
		throw std::runtime_error("Software tracing request ignored");
	if (traced && selection.active != Backend::kDxr && selection.active != Backend::kSoftware)
		throw std::runtime_error("No active backend for traced lighting");

	// Software and Auto initialize on demand. Only a resolved Auto fallback carries a DXR failure.
	const bool fallback = selection.requested == Request::kAuto &&
		(selection.active == Backend::kSoftware || selection.active == Backend::kUnavailable);
	if (fallback && selection.dxr_failure.empty()) throw std::runtime_error("Missing Auto fallback reason");
	if (!fallback && !selection.dxr_failure.empty()) throw std::runtime_error("Stale DXR failure");
}


inline void checkRequestedTracing(const IRenderer& renderer)
{
	const auto request = readRayTracingRequest();
	const auto& selection = renderer.getRayTracingSelection();
	if (!request || selection.requested != *request) throw std::runtime_error("Invalid or ignored tracing request");
	checkTracingSelection(selection, false);
	if (*request == ERayTracingRequest::kDxr) std::puts("Strict DXR active");
}


inline void checkTracingQueues(const IRenderer& renderer)
{
	const auto& selection = renderer.getRayTracingSelection();
	const auto& status = renderer.getPassFrameStatus();
	checkTracingSelection(selection, status.gi_method == EGlobalIlluminationMethod::kSoftwarePixels ||
		status.reflection_method == EReflectionMethod::kSoftware);
	if (selection.active != ERayTracingBackend::kDxr) return;
	const auto& frame = renderer.getPassMapFrameGraph();
	for (const auto& node : frame.recording.nodes)
	{
		if (node.group || node.queue == ECommandListType::kDirect) continue;
		const auto pass = engine::getGraphPassOwner(node.name, frame.settings, status);
		if (pass == ERenderPass::kGlobalIllumination || pass == ERenderPass::kSoftwareSpecular || pass == ERenderPass::kDeferredLighting)
			throw std::runtime_error("DXR lighting left the Direct queue at " + std::string(node.name));
	}
}

}  // namespace render::test
