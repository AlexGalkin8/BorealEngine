#include "d3d12commandcontext.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12pipelinestate.hpp"


namespace render {

void D3D12CommandContext::resetBindings()
{
	graphics_ = {};
	indirect_signature_ = nullptr;
	invalidateComputeBindings();
}


void D3D12CommandContext::invalidateComputeBindings()
{
	compute_ = {};
	compute_bound_ = false;
}


void D3D12CommandContext::setPipelineState(ID3D12GraphicsCommandList& list, ECommandListType type, IPipelineState& pipeline_state)
{
	switch (pipeline_state.getType())
	{
	case EPipelineType::kGraphics:
	{
		ASSERT_MSG_RETURN_VOID(type == ECommandListType::kDirect, "Graphics PSO requires a direct list");
		const D3D12GraphicsPipelineState& d3d12_pso = static_cast<const D3D12GraphicsPipelineState&>(pipeline_state);
		ID3D12RootSignature* root_signature = d3d12_pso.getRootSignature();
		if (graphics_.signature != root_signature)
		{
			graphics_.failed_tables.reset();
			graphics_.signature = root_signature;
			list.SetGraphicsRootSignature(root_signature);
		}
		list.SetPipelineState(d3d12_pso.getPipelineState());
#ifdef BOREAL_PROFILING
		CommandRecordingScope::bind(d3d12_pso.profiles);
#endif
		indirect_signature_ = d3d12_pso.getIndirectDrawSignature();
		compute_bound_ = false;
		break;
	}
	case EPipelineType::kCompute:
	{
		ASSERT_MSG_RETURN_VOID(type != ECommandListType::kCopy, "Compute PSO requires a direct or compute list");
		const D3D12ComputePipelineState& d3d12_pso = static_cast<const D3D12ComputePipelineState&>(pipeline_state);
		ID3D12RootSignature* root_signature = d3d12_pso.getRootSignature();
		if (compute_.signature != root_signature)
		{
			compute_.failed_tables.reset();
			compute_.signature = root_signature;
			list.SetComputeRootSignature(root_signature);
		}
		list.SetPipelineState(d3d12_pso.getPipelineState());
#ifdef BOREAL_PROFILING
		CommandRecordingScope::bind(d3d12_pso.profiles);
#endif
		compute_bound_ = true;
		break;
	}
	case EPipelineType::kMesh:
		ASSERT_FAIL("Mesh PSO binding is not implemented");
		break;
	}
}


void D3D12CommandContext::setDescriptorSet(D3D12CommandList& commands, ID3D12GraphicsCommandList& list,
	uint32_t root_parameter_index, std::span<const DescriptorResource> resources)
{
	ASSERT_MSG_RETURN_VOID(compute_bound_ || graphics_.signature, "Descriptor tables require a bound pipeline");
	auto& failed_tables = compute_bound_ ? compute_.failed_tables : graphics_.failed_tables;
	ASSERT_MSG_RETURN_VOID(root_parameter_index < failed_tables.size(), "Invalid descriptor table root index");
	failed_tables.set(root_parameter_index);
	ASSERT_MSG_RETURN_VOID(commands.getType() != ECommandListType::kCopy && !resources.empty(),
		"Descriptor tables require a graphics or compute list and at least one descriptor");

	const auto table = descriptors_.getOrCreate(commands, resources);
	if (table.ptr == 0)
	{
		return;
	}

	if (compute_bound_)
	{
		list.SetComputeRootDescriptorTable(root_parameter_index, table);
	}
	else
	{
		list.SetGraphicsRootDescriptorTable(root_parameter_index, table);
	}
	failed_tables.reset(root_parameter_index);
}

}  // namespace render
