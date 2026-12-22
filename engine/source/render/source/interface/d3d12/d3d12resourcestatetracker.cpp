#include "d3d12resourcestatetracker.hpp"
#include "d3d12buffer.hpp"
#include "d3d12renderdevice.hpp"
#include "d3d12texture.hpp"


namespace render {

static constexpr D3D12_RESOURCE_STATES translateResourceState(EResourceState state)
{
	switch (state)
	{
	case EResourceState::kCommon:          return D3D12_RESOURCE_STATE_COMMON;
	case EResourceState::kRenderTarget:    return D3D12_RESOURCE_STATE_RENDER_TARGET;
	case EResourceState::kPresent:         return D3D12_RESOURCE_STATE_PRESENT;
	case EResourceState::kCopyDest:        return D3D12_RESOURCE_STATE_COPY_DEST;
	case EResourceState::kCopySrc:         return D3D12_RESOURCE_STATE_COPY_SOURCE;
	case EResourceState::kGenericRead:     return D3D12_RESOURCE_STATE_GENERIC_READ;
	case EResourceState::kDepthWrite:      return D3D12_RESOURCE_STATE_DEPTH_WRITE;
	case EResourceState::kDepthRead:       return D3D12_RESOURCE_STATE_DEPTH_READ;
	case EResourceState::kShaderResource:  return D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
	case EResourceState::kUnorderedAccess: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	case EResourceState::kIndirectArgument: return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
	case EResourceState::kShaderResourceIndirectArgument: return D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
	default:                               return D3D12_RESOURCE_STATE_COMMON;
	}
}

D3D12ResourceStateTracker::D3D12ResourceStateTracker(D3D12RenderDevice& device, ID3D12GraphicsCommandList& commands, ECommandListType type)
	: device_(device)
	, commands_(commands)
	, type_(type)
{}


void D3D12ResourceStateTracker::reset()
{
	pending_barrier_count_ = 0;
	buffer_states_.clear();
	texture_states_.clear();
#ifndef BOREAL_DEPLOY
	barrier_stats_ = {};
#endif
}


static D3D12_RESOURCE_BARRIER textureTransition(const ITexture& texture, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition = { static_cast<const D3D12Texture&>(texture).getResource(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
	return barrier;
}


D3D12ResourceStateTracker::TextureState& D3D12ResourceStateTracker::textureState(const D3D12Texture& texture, bool automatic_entry)
{
	for (auto& entry : texture_states_)
	{
		if (entry.texture == &texture)
		{
			return entry;
		}
	}
	const auto initial = texture.direct_state_.load(std::memory_order_relaxed);
	return texture_states_.emplace_back(&texture, initial, initial, automatic_entry);
}


void D3D12ResourceStateTracker::initializeTargets(const std::vector<const D3D12Texture*>& targets)
{
	// Placed RT/DS resources require a full initialization before their first draw or shader read.
	// Clear history surfaces deterministically even when the first use only binds an SRV.
	constexpr float black[4]{};
	for (const auto* texture : targets)
	{
		if (texture->getDesc().mipCount != 1)
		{
			commands_.DiscardResource(texture->getResource(), nullptr);
		}
		for (uint32_t slice = 0; slice < texture->rtv_descriptors_.size(); ++slice)
		{
			commands_.ClearRenderTargetView(texture->getRtvHandle(slice), black, 0, nullptr);
		}
		for (uint32_t slice = 0; slice < texture->dsv_descriptors_.size(); ++slice)
		{
			commands_.ClearDepthStencilView(texture->getDsvHandle(slice), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
		}
	}
	for (const auto* texture : targets)
	{
		if (texture->hasRtv())
		{
			queueTextureTransition(*texture, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
		}
	}
}


D3D12ResourceStateTracker::Submission D3D12ResourceStateTracker::publish(
	std::unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES>& pending_buffers)
{
	Submission submission;
	// Serialized by the direct queue. A list recorded concurrently may have assumed an older entry state.
	for (const auto& entry : texture_states_)
	{
		if (entry.texture->needs_initialization_.load(std::memory_order_relaxed))
		{
			submission.targets.push_back(entry.texture);
			entry.texture->needs_initialization_.store(false, std::memory_order_relaxed);
		}
		const auto submitted = entry.texture->direct_state_.load(std::memory_order_relaxed);
		if (entry.automatic_entry && submitted != entry.initial)
		{
			submission.corrections.push_back(textureTransition(*entry.texture, submitted, entry.initial));
		}
		if (submitted != entry.current)
		{
			entry.texture->direct_state_.store(entry.current, std::memory_order_relaxed);
		}
	}
	texture_states_.clear();

#ifndef BOREAL_DEPLOY
	submission.texture_corrections = static_cast<int64_t>(submission.corrections.size());
#endif
	for (const auto& [resource, entry] : buffer_states_)
	{
		auto& submitted = pending_buffers[resource];
		if (entry.automatic_entry && submitted != entry.initial)
		{
			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			barrier.Transition = { resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, submitted, entry.initial };
			submission.corrections.push_back(barrier);
		}
		submitted = entry.current;
	}
	buffer_states_.clear();
	return submission;
}


void D3D12ResourceStateTracker::recordPrologue(const Submission& submission)
{
	initializeTargets(submission.targets);
	if (submission.corrections.empty()) return;

	// Initialization transitions must execute before any corrections for the same targets.
	flushBarriers();
	commands_.ResourceBarrier(static_cast<UINT>(submission.corrections.size()), submission.corrections.data());
#ifndef BOREAL_DEPLOY
	++barrier_stats_.batches;
	barrier_stats_.corrections = submission.texture_corrections;
	barrier_stats_.transitions += submission.texture_corrections;
	barrier_stats_.buffer_corrections = static_cast<int64_t>(submission.corrections.size()) - submission.texture_corrections;
	barrier_stats_.buffer_transitions += barrier_stats_.buffer_corrections;
#endif
}


void D3D12ResourceStateTracker::queueBarrier(const D3D12_RESOURCE_BARRIER& barrier)
{
	// Keep successive uses of the same resource in separate calls. An intervening
	// state (notably a UAV round trip) may carry ordering even without a draw.
	const auto resource = [](const D3D12_RESOURCE_BARRIER& item)
	{
		return item.Type == D3D12_RESOURCE_BARRIER_TYPE_UAV ? item.UAV.pResource : item.Transition.pResource;
	};
	for (UINT i = 0; i < pending_barrier_count_; ++i)
	{
		if (resource(pending_barriers_[i]) == resource(barrier))
		{
			flushBarriers();
			break;
		}
	}
	pending_barriers_[pending_barrier_count_++] = barrier;
	if (pending_barrier_count_ == pending_barriers_.size())
	{
		flushBarriers();
	}
}


void D3D12ResourceStateTracker::flushBarriers()
{
	if (pending_barrier_count_ == 0) return;
	commands_.ResourceBarrier(pending_barrier_count_, pending_barriers_.data());
	pending_barrier_count_ = 0;
#ifndef BOREAL_DEPLOY
	++barrier_stats_.batches;
#endif
}


void D3D12ResourceStateTracker::queueTextureTransition(const ITexture& texture, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
	queueBarrier(textureTransition(texture, before, after));
#ifndef BOREAL_DEPLOY
	++barrier_stats_.transitions;
#endif
}


void D3D12ResourceStateTracker::requireTextureStates(std::span<ITexture* const> textures, EResourceState state)
{
	const auto after = translateResourceState(state);
	for (ITexture* texture : textures)
	{
		ASSERT_MSG_RETURN_VOID(texture, "Tracked texture is null");
		auto& entry = textureState(static_cast<D3D12Texture&>(*texture), true);
		if (entry.current == after)
		{
#ifndef BOREAL_DEPLOY
			++barrier_stats_.skipped;
#endif
			continue;
		}
		queueTextureTransition(*texture, entry.current, after);
		entry.current = after;
	}
}


void D3D12ResourceStateTracker::transitionTextures(std::span<ITexture* const> textures, EResourceState from, EResourceState to)
{
	const auto before = translateResourceState(from);
	const auto after = translateResourceState(to);
	for (ITexture* texture : textures)
	{
		ASSERT_MSG_RETURN_VOID(texture, "Transition texture is null");
		if (type_ == ECommandListType::kDirect)
		{
			textureState(static_cast<D3D12Texture&>(*texture), false).current = after;
		}
		queueTextureTransition(*texture, before, after);
	}
}


void D3D12ResourceStateTracker::queueBufferTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition = { resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
	queueBarrier(barrier);
#ifndef BOREAL_DEPLOY
	++barrier_stats_.buffer_transitions;
#endif
}


void D3D12ResourceStateTracker::requireBufferState(IBuffer& buffer, EResourceState state)
{
	constexpr auto fixed = EBufferUsage::kCpuWrite | EBufferUsage::kCpuRead | EBufferUsage::kConstant | EBufferUsage::kCopyUpload;
	ASSERT_MSG_RETURN_VOID((buffer.getDesc().usage & fixed) == EBufferUsage(0), "Upload and readback buffers have fixed states");
	auto* resource = static_cast<D3D12Buffer&>(buffer).getResource();
	auto [it, inserted] = buffer_states_.try_emplace(resource);
	auto& entry = it->second;
	if (inserted)
	{
		const auto initial = device_.pendingBufferState(resource);
		entry = { initial, initial, true };
	}
	const auto after = translateResourceState(state);
	if (entry.current == after)
	{
#ifndef BOREAL_DEPLOY
		++barrier_stats_.buffer_skipped;
#endif
		return;
	}
	queueBufferTransition(resource, entry.current, after);
	entry.current = after;
}


void D3D12ResourceStateTracker::transitionBuffer(IBuffer& buffer, EResourceState from, EResourceState to)
{
	auto* resource = static_cast<D3D12Buffer&>(buffer).getResource();
	const auto after = translateResourceState(to);
	if (type_ == ECommandListType::kDirect)
	{
		buffer_states_[resource].current = after;
	}
	queueBufferTransition(resource, translateResourceState(from), after);
}


void D3D12ResourceStateTracker::bufferUavBarrier(const IBuffer& buffer)
{
	const D3D12Buffer& d3d12_buffer = static_cast<const D3D12Buffer&>(buffer);
	ASSERT_MSG_RETURN_VOID(d3d12_buffer.hasUav(), "Buffer UAV barriers require a UAV buffer");

	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
	barrier.UAV.pResource = d3d12_buffer.getResource();
	queueBarrier(barrier);
#ifndef BOREAL_DEPLOY
	++barrier_stats_.uav;
#endif
}


void D3D12ResourceStateTracker::textureUavBarrier(const ITexture& texture)
{
	ASSERT_MSG_RETURN_VOID(texture.getDesc().unordered_access, "Texture UAV barriers require a UAV texture");
	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
	barrier.UAV.pResource = static_cast<const D3D12Texture&>(texture).getResource();
	queueBarrier(barrier);
#ifndef BOREAL_DEPLOY
	++barrier_stats_.uav;
#endif
}


void D3D12ResourceStateTracker::trackDescriptorTexture(const D3D12Texture& texture)
{
	if (type_ == ECommandListType::kDirect && texture.needs_initialization_.load(std::memory_order_relaxed))
	{
		textureState(texture, true);
	}
}


void D3D12ResourceStateTracker::finishBufferUpload(ID3D12Resource& resource, EBufferUsage usage)
{
	D3D12_RESOURCE_STATES read_state = D3D12_RESOURCE_STATE_COMMON;
	if ((usage & EBufferUsage::kVertex) != EBufferUsage(0))
	{
		read_state |= D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
	}
	if ((usage & EBufferUsage::kIndex) != EBufferUsage(0))
	{
		read_state |= D3D12_RESOURCE_STATE_INDEX_BUFFER;
	}
	constexpr EBufferUsage kShaderReadUsage = EBufferUsage::kStructured | EBufferUsage::kRaw | EBufferUsage::kTypedUint32;
	if (read_state == D3D12_RESOURCE_STATE_COMMON || (usage & kShaderReadUsage) != EBufferUsage(0))
	{
		read_state |= D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
	}
	buffer_states_[&resource].current = read_state;
	queueBufferTransition(&resource, D3D12_RESOURCE_STATE_COPY_DEST, read_state);
}

}  // namespace render
