#pragma once

#include "compiledrendergraph.hpp"
#include "rendergraphbuilder.hpp"
#include "rendergraphcontext.hpp"

#include "interface/buffer.h"
#include "interface/texture.h"

#include <engine/render/passmapresources.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>


namespace render {

template<class Resource>
struct GraphResource
{
	std::string name;
	typename Resource::Desc desc;
	// Null for transient declarations. The external owner must outlive all GPU uses.
	Resource* imported = nullptr;
	std::optional<EGpuMemoryGroup> group;
	Resource** binding = nullptr;
};


class RenderGraph final
{
public:
	RenderGraph()
	{
		if (active_ && active_->program_) active_->program_->start();
	}
	RenderGraph(const RenderGraph&) = delete;
	RenderGraph& operator=(const RenderGraph&) = delete;

	// One recording owns the complete direct-queue frame, including readbacks.
	class Recording final
	{
		friend class RenderGraph;
	public:
		explicit Recording(TransientResourcePool& pool, GraphRecording* diagnostics = nullptr)
			: pool_(pool), previous_(active_)
		{
			active_ = this;
			if (diagnostics) program_.emplace(*diagnostics);
		}
		~Recording() { active_ = previous_; }
		void completeReadbacks()
		{
			for (auto& readback : readbacks_) readback();
			readbacks_.clear();
		}

		Recording(const Recording&) = delete;
		Recording& operator=(const Recording&) = delete;

	private:
		TransientResourcePool& pool_;
		Recording* previous_;
		bool running_ = false;
		std::vector<std::function<void()>> readbacks_;
		std::optional<FrameProgram> program_;
	};

	// A single schedule, handle namespace and slot table for the direct queue.
	[[nodiscard]] bool executeFrame()
	{
		if (running_ || !active_ || active_->running_) return false;
		auto* program = active_->program_ ? &*active_->program_ : nullptr;
		if (program) program->stats().declare_ms = program->elapsed();
		const auto plan = compile();
		if (program) program->stats().compile_ms = program->elapsed();
		auto& owner = active_->pool_;
		TransientResourcePool bindings(owner.device_);
		if (!owner.bindPlan(plan, bindings)) return false;
		bindings.active_build_ = build_;
		if (program)
		{
			program->stats().bind_ms = program->elapsed();
			program->culled(passes_.size() - plan.schedule_.size());
			program->reserve(plan.schedule_.size(), textures_.size() + buffers_.size(), values_.size());
			const auto track = [&](const auto& records, const auto& intervals, const auto& local)
			{
				for (size_t i = 0; i < intervals.size(); ++i)
				{
					if (!intervals[i]) continue;
					const size_t last = records[i].output ? plan.schedule_.size() - 1 : intervals[i]->last_use;
					program->track(*local.bindings[i], intervals[i]->first_use, last, !records[i].resource.imported);
				}
			};
			track(textures_, plan.textures_, bindings.textures_);
			track(buffers_, plan.buffers_, bindings.buffers_);
		}
		RecordingScope scope(active_->running_);
		run(plan, bindings, program);
		if (program) program->stats().record_ms = program->elapsed();
		return true;
	}

	// CPU consumers of recorded work must wait until the global schedule has been queued.
	static void readback(std::function<void()> callback)
	{
		if (active_) active_->readbacks_.push_back(std::move(callback));
	}

	// Declare logical resources only. The compiler will decide which need storage.
	[[nodiscard]] GraphTextureHandle createTexture(std::string_view name, const ITexture::Desc& desc,
		std::optional<EGpuMemoryGroup> group = {})
	{
		return add(textures_, name, desc, group);
	}

	// Publish a borrowed attachment to a CPU group only after culling and allocation.
	// The destination must remain valid for the entire execution of this graph.
	[[nodiscard]] GraphTextureHandle createAttachment(std::string_view name, const ITexture::Desc& desc, ITexture*& destination,
		std::optional<EGpuMemoryGroup> group = {})
	{
		const auto handle = createTexture(name, desc, group);
		if (running_) return {};
		textures_[handle.index_].resource.binding = &destination;
		return handle;
	}

	[[nodiscard]] GraphBufferHandle createBuffer(std::string_view name, const IBuffer::Desc& desc,
		std::optional<EGpuMemoryGroup> group = {})
	{
		return add(buffers_, name, desc, group);
	}

	[[nodiscard]] GraphTextureHandle importTexture(std::string_view name, ITexture& texture)
	{
		return importResource(textures_, name, texture);
	}

	[[nodiscard]] GraphBufferHandle importBuffer(std::string_view name, IBuffer& buffer)
	{
		return importResource(buffers_, name, buffer);
	}

	// Read-only external bindings do not request transitions or expose mutable handles.
	void read(RenderGraphBuilder& builder, std::string_view name, const ITexture& texture)
	{
		builder.read(importTexture(name, const_cast<ITexture&>(texture)));
	}

	void read(RenderGraphBuilder& builder, std::string_view name, const IBuffer& buffer)
	{
		builder.read(importBuffer(name, const_cast<IBuffer&>(buffer)));
	}

	// Returned records remain valid until reset or destruction.
	const GraphResource<ITexture>* getTexture(GraphTextureHandle handle) const
	{
		return lookup(textures_, handle);
	}

	const GraphResource<IBuffer>* getBuffer(GraphBufferHandle handle) const
	{
		return lookup(buffers_, handle);
	}

	// Setup runs now. Captures in execute must survive until graph execution.
	template<class Setup>
	[[nodiscard]] bool addPass(std::string_view name, Setup&& setup, RenderGraphPass::Execute execute)
	{
		RenderGraphPass pass{};
		pass.name = name;
		pass.execute = std::move(execute);
		if (!pass.execute) return false;

		return publish(std::move(pass), std::forward<Setup>(setup));
	}

	[[nodiscard]] GraphValueHandle createValue(std::string_view name)
	{
		return add(values_, name, {});
	}

	// A group records its own command lists and transitions inside the direct queue batch.
	template<class Setup>
	[[nodiscard]] bool addGroup(std::string_view name, Setup&& setup, std::function<void()> record)
	{
		RenderGraphPass pass{};
		pass.name = name;
		pass.group = std::move(record);
		if (!pass.group) return false;
		return publish(std::move(pass), std::forward<Setup>(setup));
	}

	const std::deque<RenderGraphPass>& passes() const { return passes_; }

	// Keep the final contents of a logical resource, for example a debug view.
	// Reserve its contents through the final pass without transferring ownership.
	[[nodiscard]] bool markOutput(GraphTextureHandle handle) { return markOutput(textures_, handle); }
	[[nodiscard]] bool markOutput(GraphBufferHandle handle) { return markOutput(buffers_, handle); }

	// Recompile after changing the graph. Analyze only the final execution order.
	[[nodiscard]] CompiledRenderGraph compile() const
	{
		CompiledRenderGraph result(build_, textures_.size(), buffers_.size());
		result.revision_ = revision_;
		result.schedule_ = cullPasses();
		planResources(result);
		planBarriers(result.schedule_, result.texture_slots_, result.texture_barriers_, &RenderGraphPass::textures);
		planBarriers(result.schedule_, result.buffer_slots_, result.buffer_barriers_, &RenderGraphPass::buffers);
		return result;
	}

	// Record into the frame's direct queue. The caller submits the batch and
	// passes its fence to pool.recordSubmission() alongside other frame resources.
	[[nodiscard]] bool execute(const CompiledRenderGraph& compiled, TransientResourcePool& pool) const
	{
		if (running_ || compiled.build_ != build_ || compiled.revision_ != revision_) return false;
		if (compiled.schedule_.empty()) return true;
		if (!pool.allocate(compiled)) return false;

		run(compiled, pool, nullptr);
		return true;
	}

	void reset()
	{
		if (running_) return;
		passes_.clear();
		values_.clear();
		textures_.clear();
		buffers_.clear();
		build_ = ++next_build_;
		revision_ = 0;
	}

private:
	template<class Setup>
	bool publish(RenderGraphPass pass, Setup&& setup)
	{
		if (running_) return false;
		RenderGraphBuilder builder(pass);
		std::forward<Setup>(setup)(builder);
		if (!builder.valid_) return false;
		if (pass.group)
		{
			if (pass.single_dispatch) return false;
			// Groups can write explicitly bound attachments. Their child passes handle transitions.
			for (const auto& access : pass.textures)
			{
				const auto* resource = getTexture(access.handle);
				if (access.state || !resource || (!resource->imported && !resource->binding && access.write)) return false;
			}
			for (const auto& access : pass.buffers)
			{
				const auto* resource = getBuffer(access.handle);
				if (access.state || !resource || (!resource->imported && !resource->binding && access.write)) return false;
			}
		}

		// Validate the entire declaration before publishing any readers or writers.
		if (!collectDependencies(values_, pass.values, pass.dependencies) ||
			!collectDependencies(textures_, pass.textures, pass.dependencies) ||
			!collectDependencies(buffers_, pass.buffers, pass.dependencies))
		{
			return false;
		}
		auto& dependencies = pass.dependencies;
		std::sort(dependencies.begin(), dependencies.end());
		dependencies.erase(std::unique(dependencies.begin(), dependencies.end()), dependencies.end());

		const size_t index = passes_.size();
		passes_.push_back(std::move(pass));
		recordAccesses(values_, passes_.back().values, index);
		recordAccesses(textures_, passes_.back().textures, index);
		recordAccesses(buffers_, passes_.back().buffers, index);
		++revision_;
		return true;
	}

	std::vector<size_t> cullPasses() const
	{
		auto live_values = liveOutputs(values_);
		auto live_textures = liveOutputs(textures_);
		auto live_buffers = liveOutputs(buffers_);
		std::vector<size_t> schedule;
		schedule.reserve(passes_.size());

		// Ordering constraints alone do not make a pass necessary. Walk back
		// from observable results, following only the contents actually read.
		for (size_t i = passes_.size(); i > 0; --i)
		{
			const RenderGraphPass& pass = passes_[i - 1];
			if (!pass.has_side_effects && !writesLive(pass.values, live_values) &&
				!writesLive(pass.textures, live_textures) && !writesLive(pass.buffers, live_buffers))
			{
				continue;
			}
			schedule.push_back(i - 1);
			propagateReads(pass.values, live_values);
			propagateReads(pass.textures, live_textures);
			propagateReads(pass.buffers, live_buffers);
		}

		// addPass only creates edges to earlier passes, so declaration order
		// is already a valid topological order for the surviving passes.
		std::reverse(schedule.begin(), schedule.end());
		return schedule;
	}

	template<class Resource>
	struct Record
	{
		GraphResource<Resource> resource;
		std::optional<size_t> writer;
		std::vector<size_t> readers;
		bool output = false;
	};

	template<class Resource>
	using Records = std::deque<Record<Resource>>;

	template<class Resource>
	using Accesses = std::vector<GraphAccess<GraphResourceHandle<Resource>>>;

	template<class Resource>
	static void planAllocations(const Records<Resource>& records, const Accesses<Resource>& accesses,
		const CompiledRenderGraph::Lifetimes& lifetimes, CompiledRenderGraph::AllocationPlan<Resource>& plan, size_t position, size_t end)
	{
		for (const auto& access : accesses)
		{
			const size_t index = access.handle.index_;
			const auto& record = records[index];
			const GraphResourceLifetime interval = *lifetimes[index];
			if (interval.first_use != position) continue;
			if (record.resource.imported)
			{
				plan.imports.emplace_back(index, record.resource.imported);
				continue;
			}

			CompiledRenderGraph::assignSlot(plan, index, record.resource.desc, position, record.output ? end : interval.last_use, record.resource.group, record.output);
		}
	}

	template<class Resource>
	bool markOutput(Records<Resource>& records, GraphResourceHandle<Resource> handle)
	{
		if (running_ || !lookup(records, handle)) return false;
		auto& record = records[handle.index_];
		if (!record.writer && !record.resource.imported) return false;
		if (!record.output)
		{
			record.output = true;
			++revision_;
		}
		return true;
	}

	template<class Resource>
	static std::vector<uint8_t> liveOutputs(const Records<Resource>& records)
	{
		std::vector<uint8_t> live;
		live.reserve(records.size());
		for (const auto& record : records)
		{
			live.push_back(record.output || record.resource.imported);
		}
		return live;
	}

	template<class Resource>
	static bool writesLive(const Accesses<Resource>& accesses, const std::vector<uint8_t>& live)
	{
		for (const auto& access : accesses)
		{
			if (access.write && live[access.handle.index_]) return true;
		}
		return false;
	}

	template<class Resource>
	static void propagateReads(const Accesses<Resource>& accesses, std::vector<uint8_t>& live)
	{
		// The builder merges all accesses per handle. A full overwrite kills
		// the old value, while a read-modify-write still needs its producer.
		for (const auto& access : accesses)
		{
			live[access.handle.index_] = access.read;
		}
	}

	template<class Resource>
	bool collectDependencies(const Records<Resource>& records, const Accesses<Resource>& accesses, std::vector<size_t>& dependencies) const
	{
		for (const auto& access : accesses)
		{
			const auto* resource = lookup(records, access.handle);
			if (!resource) return false;
			const auto& record = records[access.handle.index_];
			if (access.read && !resource->imported && !record.writer) return false;

			// Reads consume the last write. Writes also preserve write order.
			if (record.writer) dependencies.push_back(*record.writer);
			if (access.write)
			{
				// An overwrite must not race any readers of the previous contents.
				dependencies.insert(dependencies.end(), record.readers.begin(), record.readers.end());
			}
		}
		return true;
	}

	template<class Resource>
	static void recordAccesses(Records<Resource>& records, const Accesses<Resource>& accesses, size_t index)
	{
		for (const auto& access : accesses)
		{
			auto& record = records[access.handle.index_];
			if (access.write)
			{
				record.writer = index;
				record.readers.clear();
			}
			else
			{
				record.readers.push_back(index);
			}
		}
	}

	template<class Resource>
	GraphResourceHandle<Resource> add(Records<Resource>& records, std::string_view name, const typename Resource::Desc& desc,
		std::optional<EGpuMemoryGroup> group = {}, Resource* imported = nullptr)
	{
		if (running_) return {};
		records.push_back({ { std::string(name), desc, imported, group }, {}, {} });
		++revision_;
		return { build_, records.size() - 1 };
	}

	template<class Resource>
	GraphResourceHandle<Resource> importResource(Records<Resource>& records, std::string_view name, Resource& resource)
	{
		// Multiple passes importing the same object must see a single dependency.
		for (size_t i = 0; i < records.size(); ++i)
		{
			if (records[i].resource.imported == &resource)
			{
				return { build_, i };
			}
		}
		return add(records, name, resource.getDesc(), {}, &resource);
	}

	template<class Resource>
	const GraphResource<Resource>* lookup(const Records<Resource>& records, GraphResourceHandle<Resource> handle) const
	{
		if (handle.build_ != build_ || handle.index_ >= records.size()) return nullptr;
		return &records[handle.index_].resource;
	}

private:
	template<class Resource>
	void planBarriers(const std::vector<size_t>& schedule, const CompiledRenderGraph::AllocationPlan<Resource>& allocation,
		GraphBarrierPlan<Resource>& result, Accesses<Resource> RenderGraphPass::* accesses) const
	{
		constexpr auto uav = EResourceState::kUnorderedAccess;
		// Imports are deduplicated at declaration. Transients sharing a slot must
		// also share the state chain, even across different logical handles.
		const size_t slots = allocation.slots.size();
		std::vector<std::optional<size_t>> previous(slots + allocation.indices.size());
		result.steps_.reserve(allocation.indices.size());
		result.offsets_.reserve(schedule.size() + 1);
		for (size_t index : schedule)
		{
			const auto& pass = passes_[index];
			result.offsets_.push_back(result.steps_.size());
			for (const auto& access : pass.*accesses)
			{
				const size_t logical = access.handle.index_;
				const size_t chain = allocation.indices[logical].value_or(slots + logical);
				auto& last = previous[chain];
				// A dynamically bound resource or a skipped branch cannot establish a known next state.
				if (!access.state && !access.final_state)
				{
					last.reset();
					continue;
				}
				auto& step = result.steps_.emplace_back(GraphBarrier<Resource>{ access.handle, access.state, access.final_state });
				step.chain = chain;
				if (last && access.state && !pass.condition)
				{
					auto& producer = result.steps_[*last];
					const auto before = producer.exit ? producer.exit : producer.entry;
					if (before == step.entry)
					{
						step.action = producer.order_at_exit ? EGraphBarrier::kOrderUav : EGraphBarrier::kReuse;
					}
					// A transition away from UAV also provides ordering.
					producer.order_at_exit = false;
				}
				step.order_at_exit = pass.single_dispatch && access.state == uav &&
					(!access.final_state || access.final_state == uav);
				if (pass.condition) last.reset();
				else last = result.steps_.size() - 1;
			}
		}
		result.offsets_.push_back(result.steps_.size());
	}

	void planResources(CompiledRenderGraph& result) const
	{
		for (size_t position = 0; position < result.schedule_.size(); ++position)
		{
			const RenderGraphPass& pass = passes_[result.schedule_[position]];
			CompiledRenderGraph::recordUses(result.textures_, pass.textures, position);
			CompiledRenderGraph::recordUses(result.buffers_, pass.buffers, position);
		}

		// Visit first uses in schedule order, independent of handle creation order.
		for (size_t position = 0; position < result.schedule_.size(); ++position)
		{
			const RenderGraphPass& pass = passes_[result.schedule_[position]];
			planAllocations(textures_, pass.textures, result.textures_, result.texture_slots_, position, result.schedule_.size() - 1);
			planAllocations(buffers_, pass.buffers, result.buffers_, result.buffer_slots_, position, result.schedule_.size() - 1);
		}
	}

	size_t describe(FrameProgram& program, const RenderGraphPass& pass,
		const TransientResourcePool& bindings, size_t position) const
	{
		const auto node = program.begin(pass.name, bool(pass.group), position,
			pass.textures.size() + pass.buffers.size() + pass.values.size());
		const auto declare = [&](const auto& accesses, const auto& records, const auto& local)
		{
			for (const auto& access : accesses)
			{
				const size_t index = access.handle.index_;
				const auto& resource = records[index].resource;
				auto* value = local.bindings[index];
				const auto id = program.bind(*value, resource.name, &resource,
					resource.imported != nullptr);
				program.access(node, id, access.read, access.write);
			}
		};
		declare(pass.textures, textures_, bindings.textures_);
		declare(pass.buffers, buffers_, bindings.buffers_);
		for (const auto& access : pass.values)
		{
			const auto index = access.handle.index_;
			const auto id = program.value(index, values_[index].resource.name);
			program.access(node, id, access.read, access.write);
		}
		return node;
	}

	struct RecordingScope
	{
		explicit RecordingScope(bool& flag) : running(flag) { running = true; }
		~RecordingScope() { running = false; }
		bool& running;
	};

	void run(const CompiledRenderGraph& plan, TransientResourcePool& bindings, FrameProgram* program) const
	{
		for (size_t i = 0; i < textures_.size(); ++i)
		{
			const auto& resource = textures_[i].resource;
			if (!resource.binding) continue;
			auto* texture = bindings.textures_.bindings[i];
			*resource.binding = texture;
			if (texture) SET_RENDER_OBJECT_DEBUG_NAME(*texture, "{}", resource.name);
		}
		RecordingScope scope(running_);
		GraphCommandScratch scratch;
		scratch.textures.resize(plan.textureSlots().size() + textures_.size());
		scratch.buffers.resize(plan.bufferSlots().size() + buffers_.size());
		for (size_t i = 0; i < plan.schedule_.size(); ++i) recordPass(plan, bindings, program, i, scratch);
	}

	void recordPass(const CompiledRenderGraph& plan, TransientResourcePool& bindings, FrameProgram* program, size_t position,
		GraphCommandScratch& scratch) const
	{
		auto& device = bindings.device_;
		const auto& pass = passes_[plan.schedule_[position]];
		if (pass.condition && !pass.condition())
		{
			if (program) ++program->stats().guarded;
			return;
		}
		const size_t node = program ? describe(*program, pass, bindings, position) : 0;
		if (pass.group)
		{
			pass.group();
		}
		else
		{
			auto& commands = device.acquireCommandList(ECommandListType::kDirect, pass.name);
			{
				RenderGraphContext context(commands, pass, bindings, program, node, scratch);
				context.prepare(plan.textureBarriers(position), plan.bufferBarriers(position));
				pass.execute(context);
				context.finish(plan.textureBarriers(position), plan.bufferBarriers(position));
			}
			device.submitCommandList(commands);
		}
	}

	inline static thread_local Recording* active_ = nullptr;
	// Separate graph instances and successive builds can reuse the same slot indices.
	inline static std::atomic<uint64_t> next_build_ = 0;
	uint64_t build_ = ++next_build_;
	uint64_t revision_ = 0;
	Records<GraphValue> values_;
	Records<ITexture> textures_;
	Records<IBuffer> buffers_;
	std::deque<RenderGraphPass> passes_;
	mutable bool running_ = false;
};

}  // namespace render
