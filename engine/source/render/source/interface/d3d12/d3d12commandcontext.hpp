#pragma once

#include "d3d12descriptorcontext.hpp"
#include "interface/resourcelayoutstate.hpp"

#include <bitset>


namespace render {

// Each recording owns its binding state. Native work may invalidate the bindings
// without invalidating the immutable descriptor tables in the device heap.
class D3D12CommandContext
{
public:
	void resetBindings();
	void invalidateComputeBindings();
	void setPipelineState(ID3D12GraphicsCommandList& list, ECommandListType type, IPipelineState& pipeline);
	void setDescriptorSet(D3D12CommandList& commands, ID3D12GraphicsCommandList& list, uint32_t index, std::span<const DescriptorResource> resources);

	bool graphicsBound() const { return !compute_bound_ && graphics_.signature; }
	bool computeBound() const { return compute_bound_; }
	bool hasDescriptorBindingFailure() const { return activeBindings().failed_tables.any(); }
	ID3D12CommandSignature* indirectSignature() const { return indirect_signature_; }
	D3D12DescriptorContext& descriptors() { return descriptors_; }

private:
	struct Bindings
	{
		ID3D12RootSignature* signature = nullptr;
		std::bitset<kMaxRootParameters> failed_tables;
	};

	const Bindings& activeBindings() const { return compute_bound_ ? compute_ : graphics_; }

	Bindings graphics_;
	Bindings compute_;
	bool compute_bound_ = false;
	ID3D12CommandSignature* indirect_signature_ = nullptr;
	D3D12DescriptorContext descriptors_;
};

}  // namespace render
