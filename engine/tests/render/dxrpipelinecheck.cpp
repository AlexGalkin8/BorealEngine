#include "interface/d3d12/d3d12raypipelines.hpp"
#include "interface/pipelinestate.hpp"
#include "interface/raytracingselection.hpp"
#include "shaderpermutation.hpp"

#include <array>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>


namespace {

using namespace render;
using Request = ERayTracingRequest;
using Backend = ERayTracingBackend;


void check(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}


void checkDescriptor(const RootParameter& parameter, DescriptorType type, uint32_t slot)
{
	check(parameter.isSRVDescriptor() || parameter.isUAVDescriptor(), "Expected an SRV or UAV root descriptor");
	const auto& descriptor = parameter.getAsDescriptor();
	check(descriptor.type == type && descriptor.shader_register == slot && descriptor.register_space == 0, "Incorrect root descriptor");
}


void checkPipeline(const ComputePipelineDesc& desc, uint32_t stage)
{
	const auto& state = desc.shader_state;
	const auto& layout = desc.resource_layout_state;
	const bool surface = stage == 2;
	const bool closest = stage == 1;
	check(state.shader_name == (surface ? "raytracing/bvh/radeon_surface_update" : "raytracing/traversal/dxr_trace"), "Wrong shader");
	if (stage == 0)
	{
		check(state.defines.size() == 1 && state.defines.front() == ShaderDefine{ L"RAY_TRACE_ANY", L"1" }, "Wrong visibility permutation");
	}
	else check(state.defines.empty(), "Unexpected shader defines");

	const std::wstring name(state.shader_name.begin(), state.shader_name.end());
	ShaderPermutation shader{ L"engine:/" + name + L".hlsl", L"computeShader", L"cs_6_6", state.defines };
	std::wstring error;
	check(validatePermutation(shader, error) && !shader.developmentOnly(), "Required ray tracing shader missing from Deploy registry");

	check(layout.getNumRootParameters() == (surface ? 5u : closest ? 6u : 4u), "Wrong root parameter count");
	check(layout[0].isConstants32Bits(), "Missing ray tracing root constants");
	const auto& constants = layout[0].getAsConstants32Bits();
	check(constants.shader_register == 0 && constants.register_space == 0 &&
		constants.num_32bit_constants == (surface ? 17u : 4u), "Wrong ray tracing constants");
	checkDescriptor(layout[1], DescriptorType::kSRV, 0);
	if (surface) checkDescriptor(layout[2], DescriptorType::kSRV, 1);
	checkDescriptor(layout[surface ? 3 : 2], DescriptorType::kUAV, 0);
	checkDescriptor(layout[surface ? 4 : 3], DescriptorType::kUAV, 1);
	if (closest)
	{
		checkDescriptor(layout[4], DescriptorType::kSRV, 1);
		checkDescriptor(layout[5], DescriptorType::kSRV, 2);
	}
}


struct Pipeline final : IPipelineState
{
	Pipeline() : IPipelineState(EPipelineType::kCompute) {}
	void setGpuDebugName() override {}
};


struct TestPipelines
{
	std::array<Pipeline, 3> states;
	uint32_t available = 0;
	uint32_t calls = 0;

	IPipelineState* createPipelineState(const ComputePipelineDesc& desc)
	{
		check(calls < states.size(), "Unexpected extra pipeline request");
		const auto stage = calls++;
		checkPipeline(desc, stage);
		return (available & (1u << stage)) ? &states[stage] : nullptr;
	}
};


void checkStartup(const RayTracingDeviceSupport& device, Request request, uint32_t available, bool software)
{
	TestPipelines pipelines;
	pipelines.available = available;
	uint32_t software_calls = 0;
	// Stale diagnostics from a previous attempt must not survive a fresh selection.
	RayTracingSelection selection{ request, Backend::kDxr, "stale" };
	const auto selected = createRayTracingBackend(device, selection,
		[&](std::string& reason) -> std::optional<Backend>
		{
			const auto states = createDxrPipelines(pipelines, reason);
			if (!states) return std::nullopt;
			check(&states->visibility == &pipelines.states[0] && &states->closest_hit == &pipelines.states[1] &&
				&states->surface_update == &pipelines.states[2], "Mixed pipeline identities");
			return Backend::kDxr;
		},
		[&]() -> std::optional<Backend>
		{
			++software_calls;
			if (!software) return std::nullopt;
			return Backend::kSoftware;
		});

	const bool eligible = device.tier_query_succeeded && device.dxr_tier >= 11 && device.shader_model_query_succeeded &&
		device.shader_model_6_6 && device.build_interfaces;
	const bool try_dxr = request != Request::kSoftware && eligible;
	const bool hardware = try_dxr && available == 7;
	const bool try_software = request != Request::kDxr && !hardware;
	const auto expected = hardware ? Backend::kDxr : try_software && software ? Backend::kSoftware : Backend::kUnavailable;
	check(selection.active == expected && selection.requested == request, "Wrong backend status");
	check(selected.has_value() == (expected != Backend::kUnavailable) && (!selected || *selected == expected), "Wrong tracer");
	check(software_calls == (try_software ? 1u : 0u), "Unexpected software initialization");
	const uint32_t stages = !(available & 1) ? 1 : !(available & 2) ? 2 : 3;
	check(pipelines.calls == (try_dxr ? stages : 0), "Created pipelines after a failure or skipped a required stage");
	if (try_dxr && !hardware)
	{
		constexpr std::string_view names[] = { "visibility", "closest-hit", "surface update" };
		check(selection.dxr_failure.find(names[stages - 1]) != std::string::npos, "Missing first failed pipeline name");
	}
	else
	{
		const std::string_view reason = request == Request::kSoftware ? "" : dxrSupportFailure(device);
		check(selection.dxr_failure == reason, "Wrong DXR capability diagnostic");
	}
}

}  // namespace


int main()
try
{
	uint32_t count = 0;
	for (const auto tier : { 0u, 10u, 11u, 12u })
	{
		for (uint32_t flags = 0; flags < 16; ++flags)
		{
			const render::RayTracingDeviceSupport device{ tier, bool(flags & 1), bool(flags & 2), bool(flags & 4), bool(flags & 8) };
			for (const auto request : { Request::kSoftware, Request::kAuto, Request::kDxr })
			{
				for (uint32_t available = 0; available < 8; ++available)
				{
					for (const bool software : { false, true })
					{
						checkStartup(device, request, available, software);
						++count;
					}
				}
			}
		}
	}
	std::printf("PASS %u ray tracing startup cases with production pipeline layouts (CPU only)\n", count);
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
