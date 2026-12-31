#include "d3d12resourcestatetracker.hpp"
#include "d3d12buffer.hpp"
#include "d3d12renderdevice.hpp"
#include "d3d12texture.hpp"


namespace render {

bool D3D12ResourceStateTracker::supports(EResourceState state) const
{
	if (type_ == ECommandListType::kDirect) return true;
	if (state == EResourceState::kCommon || state == EResourceState::kCopySrc || state == EResourceState::kCopyDest) return true;
	return type_ == ECommandListType::kCompute && (state == EResourceState::kShaderResource || state == EResourceState::kGenericRead ||
		state == EResourceState::kUnorderedAccess || state == EResourceState::kIndirectArgument ||
		state == EResourceState::kShaderResourceIndirectArgument);
}


D3D12_RESOURCE_STATES D3D12ResourceStateTracker::translate(EResourceState state) const
{
	// Copy operates on COMMON layouts. Its copy accesses promote implicitly and decay at the batch boundary.
	if (type_ == ECommandListType::kCopy) return D3D12_RESOURCE_STATE_COMMON;
	const auto srv = type_ == ECommandListType::kCompute
		? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
	switch (state)
	{
	case EResourceState::kCommon:          return D3D12_RESOURCE_STATE_COMMON;
	case EResourceState::kRenderTarget:    return D3D12_RESOURCE_STATE_RENDER_TARGET;
	case EResourceState::kPresent:         return D3D12_RESOURCE_STATE_PRESENT;
	case EResourceState::kCopyDest:        return D3D12_RESOURCE_STATE_COPY_DEST;
	case EResourceState::kCopySrc:         return D3D12_RESOURCE_STATE_COPY_SOURCE;
	case EResourceState::kGenericRead:     return type_ == ECommandListType::kCompute
		? srv | D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
		: D3D12_RESOURCE_STATE_GENERIC_READ;
	case EResourceState::kDepthWrite:      return D3D12_RESOURCE_STATE_DEPTH_WRITE;
	case EResourceState::kDepthRead:       return D3D12_RESOURCE_STATE_DEPTH_READ;
	case EResourceState::kShaderResource:  return srv;
	case EResourceState::kUnorderedAccess: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	case EResourceState::kIndirectArgument: return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
	case EResourceState::kShaderResourceIndirectArgument: return srv | D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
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
	auto fallback = texture.timeline_->state.load(std::memory_order_relaxed);
	// Never encode a graphics-only StateBefore on Compute. Copy acquires textures in COMMON.
	constexpr auto graphics = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_RENDER_TARGET |
		D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_INDEX_BUFFER;
	if (type_ == ECommandListType::kCopy || (type_ == ECommandListType::kCompute && (fallback & graphics)))
		fallback = D3D12_RESOURCE_STATE_COMMON;
	const auto initial = device_.pendingState(type_, texture.getResource(), fallback);
	return texture_states_.emplace_back(&texture, initial, initial, automatic_entry);
}


void D3D12ResourceStateTracker::initializeTargets(const std::vector<const D3D12Texture*>& targets)
{
	// Placed RT/DS resources require a full initialization before their first draw or shader read.
	// Clear history surfaces deterministically even when the first use only binds an SRV.
	constexpr float black[4]{};
	for (const auto* texture : targets)
	{
		texture->needs_initialization_.store(false, std::memory_order_relaxed);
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


D3D12ResourceStateTracker::Submission D3D12ResourceStateTracker::publish(BatchStates& states)
{
	Submission submission;
	// Only reconcile lists within this batch. Other queues may still execute before it.
	const auto merge = [&](ID3D12Resource* resource, const BatchState& state)
	{
		auto [it, first] = states.try_emplace(resource, state);
		if (first) return;
		auto& previous = it->second;
		if (state.automatic_entry && previous.current != state.initial)
		{
			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Transition = { resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, previous.current, state.initial };
			submission.corrections.push_back(barrier);
		}
		previous.current = state.current;
	};
	for (const auto& entry : texture_states_)
	{
		const auto& texture = *entry.texture;
		const auto* target = texture.needs_initialization_.load(std::memory_order_relaxed) ? &texture : nullptr;
		merge(texture.getResource(), { texture.timeline_, target, entry.initial, entry.current, true, true });
	}
	texture_states_.clear();
#ifndef BOREAL_DEPLOY
	submission.texture_corrections = static_cast<int64_t>(submission.corrections.size());
#endif
	for (const auto& [resource, entry] : buffer_states_)
		merge(resource, { entry.timeline, nullptr, entry.initial, entry.current, false, entry.automatic_entry });
	buffer_states_.clear();
	return submission;
}


D3D12ResourceStateTracker::Submission D3D12ResourceStateTracker::prepare(
	const BatchStates& states, Dependencies& waits, ECommandListType type)
{
	Submission submission;
	for (const auto& [resource, entry] : states)
	{
		const auto producer = entry.timeline->last_use;
		if (!producer.empty())
		{
			auto& wait = waits[static_cast<size_t>(producer.queue)];
			if (producer.value > wait) wait = producer.value;
		}
		// All buffers participate in queue waits. Ordinary buffers decay and DXR results keep their fixed state.
		if (!entry.texture) continue;
		if (entry.target && entry.target->needs_initialization_.load(std::memory_order_relaxed))
			submission.targets.push_back(entry.target);

		const auto before = entry.timeline->state.load(std::memory_order_relaxed);
		const auto after = type == ECommandListType::kCopy ? D3D12_RESOURCE_STATE_COMMON : entry.initial;
		if (before != after)
		{
			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Transition = { resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
			submission.corrections.push_back(barrier);
		}
	}
#ifndef BOREAL_DEPLOY
	submission.texture_corrections = static_cast<int64_t>(submission.corrections.size());
#endif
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
	ASSERT_MSG_RETURN_VOID(supports(state), "Unsupported state for this command queue");
	const auto after = translate(state);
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
	ASSERT_MSG_RETURN_VOID(supports(from) && supports(to), "Unsupported texture transition for this queue");
	const auto before = translate(from);
	const auto after = translate(to);
	for (ITexture* texture : textures)
	{
		ASSERT_MSG_RETURN_VOID(texture, "Transition texture is null");
		auto& entry = textureState(static_cast<D3D12Texture&>(*texture), false);
		if (!entry.automatic_entry)
		{
			entry.initial = before;
			entry.automatic_entry = true;
		}
		entry.current = after;
		if (before != after) queueTextureTransition(*texture, before, after);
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
	ASSERT_MSG_RETURN_VOID(supports(state), "Unsupported buffer state for this command queue");
	if (isAccelerationStructure(buffer.getDesc().usage))
	{
		trackAccelerationStructure(buffer);
		return;
	}
	constexpr auto fixed = EBufferUsage::kCpuWrite | EBufferUsage::kCpuRead | EBufferUsage::kConstant | EBufferUsage::kCopyUpload;
	ASSERT_MSG_RETURN_VOID((buffer.getDesc().usage & fixed) == EBufferUsage(0), "Upload and readback buffers have fixed states");
	auto* resource = static_cast<D3D12Buffer&>(buffer).getResource();
	auto [it, inserted] = buffer_states_.try_emplace(resource);
	auto& entry = it->second;
	if (inserted)
	{
		const auto initial = device_.pendingState(type_, resource, D3D12_RESOURCE_STATE_COMMON);
		entry = { static_cast<D3D12Buffer&>(buffer).timeline_, initial, initial, true };
	}
	const auto after = translate(state);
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
	ASSERT_MSG_RETURN_VOID(supports(from) && supports(to), "Unsupported buffer transition for this queue");
	if (isAccelerationStructure(buffer.getDesc().usage))
	{
		trackAccelerationStructure(buffer);
		return;
	}
	auto* resource = static_cast<D3D12Buffer&>(buffer).getResource();
	const auto after = translate(to);
	auto& entry = buffer_states_[resource];
	entry.timeline = static_cast<D3D12Buffer&>(buffer).timeline_;
	entry.current = after;
	const auto before = translate(from);
	if (before != after) queueBufferTransition(resource, before, after);
}


void D3D12ResourceStateTracker::trackAccelerationStructure(const IBuffer& buffer)
{
	ASSERT_MSG_RETURN_VOID(type_ != ECommandListType::kCopy && isAccelerationStructure(buffer.getDesc().usage),
		"DXR tracking requires an acceleration structure and a direct or compute list");
	const auto& structure = static_cast<const D3D12Buffer&>(buffer);
	// DXR never transitions, including between lists in the same submission. UAV barriers order dependent builds and queries.
	constexpr auto state = D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
	buffer_states_.try_emplace(structure.getResource(), structure.timeline_, state, state, false);
}


void D3D12ResourceStateTracker::bufferUavBarrier(const IBuffer& buffer)
{
	const D3D12Buffer& d3d12_buffer = static_cast<const D3D12Buffer&>(buffer);
	if (isAccelerationStructure(buffer.getDesc().usage))
	{
		trackAccelerationStructure(buffer);
	}
	else
	{
		ASSERT_MSG_RETURN_VOID(d3d12_buffer.hasUav(), "Buffer UAV barriers require a UAV buffer");
	}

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
	if (texture.needs_initialization_.load(std::memory_order_relaxed))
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
