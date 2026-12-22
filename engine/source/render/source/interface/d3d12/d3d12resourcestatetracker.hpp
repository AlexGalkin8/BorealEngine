#pragma once

#include "d3d12common.hpp"
#include "interface/buffer.h"
#include "interface/commandlist.h"

#include <array>
#include <span>
#include <unordered_map>
#include <vector>


namespace render {

class D3D12RenderDevice;
class D3D12Texture;


#ifndef BOREAL_DEPLOY
struct BarrierStats
{
	int64_t transitions = 0;
	int64_t skipped = 0;
	int64_t batches = 0;
	int64_t corrections = 0;
	int64_t buffer_transitions = 0;
	int64_t buffer_skipped = 0;
	int64_t buffer_corrections = 0;
	int64_t uav = 0;
};
#endif


// One tracker per native command list. Recording is local until the direct queue publishes it.
class D3D12ResourceStateTracker
{
public:
	struct Submission
	{
		std::vector<D3D12_RESOURCE_BARRIER> corrections;
		std::vector<const D3D12Texture*> targets;
#ifndef BOREAL_DEPLOY
		int64_t texture_corrections = 0;
#endif

		bool empty() const { return corrections.empty() && targets.empty(); }
	};

	D3D12ResourceStateTracker(D3D12RenderDevice& device, ID3D12GraphicsCommandList& commands, ECommandListType type);

	void reset();
	void flushBarriers();
	void requireTextureStates(std::span<ITexture* const> textures, EResourceState state);
	void transitionTextures(std::span<ITexture* const> textures, EResourceState from, EResourceState to);
	void requireBufferState(IBuffer& buffer, EResourceState state);
	void transitionBuffer(IBuffer& buffer, EResourceState from, EResourceState to);
	void bufferUavBarrier(const IBuffer& buffer);
	void textureUavBarrier(const ITexture& texture);
	void trackDescriptorTexture(const D3D12Texture& texture);
	void finishBufferUpload(ID3D12Resource& resource, EBufferUsage usage);

	Submission publish(std::unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES>& pending_buffers);
	void recordPrologue(const Submission& submission);

#ifndef BOREAL_DEPLOY
	const BarrierStats& getStats() const { return barrier_stats_; }
#endif

private:
	struct TextureState
	{
		const D3D12Texture* texture;
		D3D12_RESOURCE_STATES initial;
		D3D12_RESOURCE_STATES current;
		bool automatic_entry;
	};

	struct BufferState
	{
		D3D12_RESOURCE_STATES initial;
		D3D12_RESOURCE_STATES current;
		bool automatic_entry;
	};

	TextureState& textureState(const D3D12Texture& texture, bool automatic_entry);
	void queueBarrier(const D3D12_RESOURCE_BARRIER& barrier);
	void queueBufferTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
	void queueTextureTransition(const ITexture& texture, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
	void initializeTargets(const std::vector<const D3D12Texture*>& targets);

	D3D12RenderDevice& device_;
	ID3D12GraphicsCommandList& commands_;
	ECommandListType type_;
	std::array<D3D12_RESOURCE_BARRIER, 16> pending_barriers_;
	UINT pending_barrier_count_ = 0;
	std::unordered_map<ID3D12Resource*, BufferState> buffer_states_;
	std::vector<TextureState> texture_states_;
#ifndef BOREAL_DEPLOY
	BarrierStats barrier_stats_;
#endif
};

}  // namespace render
