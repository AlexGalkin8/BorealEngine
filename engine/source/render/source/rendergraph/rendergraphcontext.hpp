#pragma once

#include "rendergraphpass.hpp"
#include "frameprogram.hpp"
#include "transientresourcepool.hpp"

#include "interface/commandlist.h"

#include <engine/core/utility/assert.h>

#include <cstdlib>
#include <algorithm>
#include <type_traits>


namespace render {

// Reuse temporary state storage across command lists. Only a confirmed
// boundary state can satisfy a compiled reuse request.
struct GraphCommandScratch
{
	template<class Resource>
	struct Binding
	{
		Resource* resource;
		EResourceState state;
		bool writable = false;
		bool managed = false;
	};

	std::vector<Binding<ITexture>> texture_states;
	std::vector<Binding<IBuffer>> buffer_states;
	// Concurrent lists own disjoint state chains in the same frame.
	std::span<uint8_t> textures;
	std::span<uint8_t> buffers;
};


// Workers cannot mutate FrameProgram. Replay observed accesses in schedule order
// so that lifetime validation and diagnostics see the correct logical aliases.
struct GraphRecordingLog
{
	CommandRecording recording;
	struct Access
	{
		ITexture* texture;
		IBuffer* buffer;
		bool writable;
		EResourceState state;
	};

	void replay(FrameProgram& program, size_t node)
	{
		if (!recording.thread.empty()) program.addRecording(node) = std::exchange(recording, CommandRecording{});
		for (const auto& access : accesses)
		{
			if (access.texture) program.binding(node, *access.texture, access.writable, access.state);
			else program.binding(node, *access.buffer, access.writable, access.state);
		}
		program.stats().state_requests += stats.state_requests;
		program.stats().uav_barriers += stats.uav_barriers;
		program.stats().reused_states += stats.reused_states;
		accesses.clear();
		stats = {};
	}

	GraphRecording::Statistics stats{};
	std::vector<Access> accesses;
};


// Pass-local view. Neither the command list nor the resolved objects may escape the callback.
class RenderGraphContext final : private ICommandAccessTracker
{
	friend class RenderGraph;

public:
	RenderGraphContext(const RenderGraphContext&) = delete;
	RenderGraphContext& operator=(const RenderGraphContext&) = delete;

	ITexture& getTexture(GraphTextureHandle handle) const { return require(tryGetTexture(handle), "texture"); }
	IBuffer& getBuffer(GraphBufferHandle handle) const { return require(tryGetBuffer(handle), "buffer"); }

	// Check the logical handle before resolving it. Another lifetime may share the same physical slot.
	ITexture* tryGetTexture(GraphTextureHandle handle) const
	{
		return declared(pass_.textures, handle) ? pool_.getTexture(handle) : nullptr;
	}

	IBuffer* tryGetBuffer(GraphBufferHandle handle) const
	{
		return declared(pass_.buffers, handle) ? pool_.getBuffer(handle) : nullptr;
	}

public:
	ICommandList& commands;
	size_t list_index = 0;
	size_t list_count = 1;

private:
	RenderGraphContext(ICommandList& list, const RenderGraphPass& pass, const TransientResourcePool& pool,
		FrameProgram* program, size_t node, GraphCommandScratch& scratch, GraphRecordingLog* log = nullptr)
		: commands(list)
		, scratch_(scratch)
		, program_(program)
		, log_(log)
		, stats_(program ? &program->stats() : log ? &log->stats : nullptr)
		, node_(node)
		, pass_(pass)
		, pool_(pool)
	{
		scratch_.texture_states.clear();
		scratch_.buffer_states.clear();
		commands.setAccessTracker(this);
	}

	~RenderGraphContext() { commands.setAccessTracker(nullptr); }

	void descriptors(std::span<const DescriptorResource> resources) override
	{
		for (const auto& descriptor : resources)
		{
			const auto state = descriptor.view_type == DescriptorResource::EViewType::kUAV ?
				EResourceState::kUnorderedAccess : EResourceState::kShaderResource;
			if (descriptor.resource_type == DescriptorResource::EResourceType::kTexture)
			{
				if (!descriptor.texture) continue;
				const auto& desc = descriptor.texture->getDesc();
				// Immutable material textures stay shader-readable throughout the frame.
				if (desc.render_target || desc.unordered_access || isDepthTextureFormat(desc.format))
					texture(*const_cast<ITexture*>(descriptor.texture), state);
			}
			else if (descriptor.buffer)
			{
				buffer(*const_cast<IBuffer*>(descriptor.buffer), state);
			}
		}
	}

	void texture(ITexture& resource, EResourceState state, bool clear_depth = false) override
	{
		const bool uav = state == EResourceState::kUnorderedAccess;
		const bool writable = clear_depth || uav || state == EResourceState::kRenderTarget || state == EResourceState::kCopyDest;
		if (program_) program_->binding(node_, resource, writable, state);
		else if (log_) log_->accesses.push_back({ &resource, nullptr, writable, state });
		if (setState(resource, state, scratch_.texture_states)) request(resource, state);
	}

	void buffer(IBuffer& resource, EResourceState state, bool read_only_uav = false) override
	{
		constexpr auto fixed = EBufferUsage::kCpuWrite | EBufferUsage::kCpuRead | EBufferUsage::kConstant |
			EBufferUsage::kCopyUpload | EBufferUsage::kIndex | EBufferUsage::kVertex;
		if ((resource.getDesc().usage & fixed) != EBufferUsage(0)) return;
		const bool writable = !read_only_uav && (state == EResourceState::kUnorderedAccess || state == EResourceState::kCopyDest);
		if (program_) program_->binding(node_, resource, writable, state);
		else if (log_) log_->accesses.push_back({ nullptr, &resource, writable, state });
		if (setState(resource, state, scratch_.buffer_states)) request(resource, state);
	}

	template<class Resource>
	using States = std::vector<GraphCommandScratch::Binding<Resource>>;

	template<class Resource>
	static bool setState(Resource& resource, EResourceState state, States<Resource>& states)
	{
		const bool writable = state == EResourceState::kUnorderedAccess;
		for (auto& item : states)
		{
			if (item.resource != &resource) continue;
			item.writable = writable;
			return std::exchange(item.state, state) != state;
		}
		states.push_back({ &resource, state, writable });
		return true;
	}

	// Private UAVs and multi-dispatch passes retain intra-list synchronization.
	void dispatched() override
	{
		++dispatch_count_;
		ASSERT_MSG(!pass_.single_dispatch || dispatch_count_ == 1, "Expected a single dispatch");
		for (const auto& item : scratch_.texture_states)
			if (item.writable && !item.managed) order(*item.resource);
		for (const auto& item : scratch_.buffer_states)
			if (item.writable && !item.managed) order(*item.resource);
	}

	template<class Resource>
	void request(Resource& resource, EResourceState state)
	{
		if (stats_) ++stats_->state_requests;
		if constexpr (std::is_same_v<Resource, ITexture>) commands.requireTextureState(resource, state);
		else commands.requireBufferState(resource, state);
	}

	template<class Resource>
	void order(Resource& resource)
	{
		if (stats_) ++stats_->uav_barriers;
		if constexpr (std::is_same_v<Resource, ITexture>) commands.textureUavBarrier(resource);
		else commands.bufferUavBarrier(resource);
	}

	template<class Resource>
	void apply(std::span<const GraphBarrier<Resource>> batch, States<Resource>& states, std::span<uint8_t> confirmed)
	{
		for (const auto& step : batch)
		{
			if (!step.entry) continue;
			auto& resource = resolve(step.handle);
			if (step.action == EGraphBarrier::kRequire || !confirmed[step.chain])
				request(resource, *step.entry);
			else if (stats_) ++stats_->reused_states;
			if (step.action == EGraphBarrier::kOrderUav) order(resource);
			const bool managed = pass_.single_dispatch && step.entry == EResourceState::kUnorderedAccess;
			states.push_back({ &resource, *step.entry, false, managed });
		}
	}

	ITexture& resolve(GraphTextureHandle handle) const { return *pool_.getTexture(handle); }
	IBuffer& resolve(GraphBufferHandle handle) const { return *pool_.getBuffer(handle); }

	template<class Resource>
	void complete(std::span<const GraphBarrier<Resource>> batch, const States<Resource>& states, std::span<uint8_t> confirmed)
	{
		for (const auto& step : batch)
		{
			auto& resource = resolve(step.handle);
			const auto it = std::ranges::find(states, &resource, &GraphCommandScratch::Binding<Resource>::resource);
			if (step.exit && (it == states.end() || it->state != *step.exit)) request(resource, *step.exit);
			confirmed[step.chain] = step.exit || (it != states.end() && it->state == step.entry);
			if (step.order_at_exit && confirmed[step.chain]) order(resource);
		}
	}

	void prepare(std::span<const GraphBarrier<ITexture>> textures, std::span<const GraphBarrier<IBuffer>> buffers)
	{
		apply(textures, scratch_.texture_states, scratch_.textures);
		apply(buffers, scratch_.buffer_states, scratch_.buffers);
	}

	void finish(std::span<const GraphBarrier<ITexture>> textures, std::span<const GraphBarrier<IBuffer>> buffers)
	{
		complete(textures, scratch_.texture_states, scratch_.textures);
		complete(buffers, scratch_.buffer_states, scratch_.buffers);
	}

	template<class Handle>
	static bool declared(const std::vector<GraphAccess<Handle>>& accesses, Handle handle)
	{
		for (const auto& access : accesses)
		{
			if (access.handle == handle) return true;
		}
		return false;
	}

	template<class Resource>
	Resource& require(Resource* resource, [[maybe_unused]] const char* kind) const
	{
		if (!resource)
		{
			ASSERT_FAIL("Render graph pass '%s' requested an undeclared or unbound %s", pass_.name.c_str(), kind);
			std::abort();
		}
		return *resource;
	}

private:
	GraphCommandScratch& scratch_;
	uint32_t dispatch_count_ = 0;
	FrameProgram* program_;
	GraphRecordingLog* log_;
	GraphRecording::Statistics* stats_;
	size_t node_;
	const RenderGraphPass& pass_;
	const TransientResourcePool& pool_;
};

}  // namespace render
