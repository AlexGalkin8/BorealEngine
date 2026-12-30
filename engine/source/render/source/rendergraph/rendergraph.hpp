#pragma once

#include "compiledrendergraph.hpp"
#include "rendergraphbuilder.hpp"
#include "rendergraphcontext.hpp"

#include "interface/buffer.h"
#include "interface/texture.h"

#include <engine/core/jobs/jobmanager.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/passmapresources.h>

#include <cstdlib>

#include <algorithm>
#include <array>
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
	RenderGraph() = default;
	RenderGraph(const RenderGraph&) = delete;
	RenderGraph& operator=(const RenderGraph&) = delete;

	// A single schedule, handle namespace and slot table across all GPU queues.
	[[nodiscard]] bool executeFrame(FrameRecording& recording)
	{
		if (running_ || recording.running_) return recording.fail("nested graph execution");
		auto* program = recording.program_ ? &*recording.program_ : nullptr;
		if (program) program->stats().declare_ms = program->elapsed();
		const auto plan = compile();
		if (program) program->stats().compile_ms = program->elapsed();
		auto& bindings = recording.pool_;
		if (!bindings.allocate(plan)) return recording.fail("transient resource allocation");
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
		RecordingScope scope(recording.running_);
		const bool success = run(plan, bindings, program);
		if (program) program->stats().record_ms = program->elapsed();
		if (!success) return recording.fail("command recording or submission");
		return true;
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
	// Only unambiguous, graph-produced textures can be sampled by the live inspector.
	std::optional<GraphTextureHandle> findPreviewSource(std::string_view name) const
	{
		std::optional<GraphTextureHandle> result;
		for (size_t i = 0; i < textures_.size(); ++i)
		{
			const auto& entry = textures_[i];
			if (entry.resource.name != name) continue;
			const auto& d = entry.resource.desc;
			if (result || !entry.writer || entry.resource.imported || (d.depth > 1 && !d.cube) ||
				d.format == ETextureFormat::kR8_Uint || d.format == ETextureFormat::kR16_Uint ||
				d.format == ETextureFormat::kR32_Uint) return {};
			result = GraphTextureHandle{ build_, i };
		}
		return result;
	}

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
		placeAsyncPasses(result);
		planQueues(result);
		planResources(result);
		planBarriers(result, result.texture_slots_, result.texture_barriers_, &RenderGraphPass::textures);
		planBarriers(result, result.buffer_slots_, result.buffer_barriers_, &RenderGraphPass::buffers);
		return result;
	}

	// Multi-queue graphs submit internal batches and join on Direct. The caller submits the Direct tail and
	// passes its fence to pool.recordSubmission() alongside other frame resources.
	[[nodiscard]] bool execute(const CompiledRenderGraph& compiled, TransientResourcePool& pool) const
	{
		if (running_ || compiled.build_ != build_ || compiled.revision_ != revision_) return false;
		if (compiled.schedule_.empty()) return true;
		if (!pool.allocate(compiled)) return false;

		return run(compiled, pool, nullptr);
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
	static bool validQueue(const RenderGraphPass& pass)
	{
		if (pass.queue == ECommandListType::kDirect) return true;
		if (pass.group || pass.raster_lists) return false;
		const bool compute = pass.queue == ECommandListType::kCompute;
		if (!compute && (pass.queue != ECommandListType::kCopy || pass.single_dispatch)) return false;
		const auto valid = [compute](std::optional<EResourceState> state)
		{
			using State = EResourceState;
			if (!state || state == State::kCommon || state == State::kCopySrc || state == State::kCopyDest) return true;
			return compute && (state == State::kShaderResource || state == State::kGenericRead || state == State::kUnorderedAccess ||
				state == State::kIndirectArgument || state == State::kShaderResourceIndirectArgument);
		};
		for (const auto& use : pass.textures)
			if (!valid(use.state) || !valid(use.final_state)) return false;
		for (const auto& use : pass.buffers)
			if (!valid(use.state) || !valid(use.final_state)) return false;
		return true;
	}

	template<class Setup>
	bool publish(RenderGraphPass pass, Setup&& setup)
	{
		if (running_) return false;
		RenderGraphBuilder builder(pass);
		std::forward<Setup>(setup)(builder);
		if (!builder.valid_ || !validQueue(pass)) return false;
		if (pass.overlap_target && (pass.queue != ECommandListType::kCompute || !pass.parallel_recording ||
			pass.has_side_effects || !getTexture(*pass.overlap_target))) return false;
		if (pass.raster_lists)
		{
			if (pass.group || pass.parallel_recording || pass.condition || pass.has_side_effects || pass.single_dispatch) return false;
			for (const auto& access : pass.textures)
			{
				if (access.final_state || access.state == EResourceState::kUnorderedAccess) return false;
				if (access.write && access.state != EResourceState::kRenderTarget && access.state != EResourceState::kDepthWrite) return false;
			}
			for (const auto& access : pass.buffers)
				if (access.write || access.final_state || access.state == EResourceState::kUnorderedAccess) return false;
			for (const auto& access : pass.values)
				if (access.write) return false;
		}
		if (pass.group)
		{
			if (pass.single_dispatch) return false;
			// CPU groups cannot record entry or exit transitions.
			for (const auto& access : pass.textures)
			{
				const auto* resource = getTexture(access.handle);
				if (access.state || access.final_state || !resource || (!resource->imported && !resource->binding && access.write)) return false;
			}
			for (const auto& access : pass.buffers)
			{
				const auto* resource = getBuffer(access.handle);
				if (access.state || access.final_state || !resource || (!resource->imported && !resource->binding && access.write)) return false;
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
			propagateReads(pass.values, live_values, bool(pass.condition));
			propagateReads(pass.textures, live_textures, bool(pass.condition));
			propagateReads(pass.buffers, live_buffers, bool(pass.condition));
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
	static void planAllocations(CompiledRenderGraph& graph, const Records<Resource>& records, const Accesses<Resource>& accesses,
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

			graph.assignSlot(plan, index, record.resource.desc, position, record.output ? end : interval.last_use,
				record.resource.group, record.output);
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
	static void propagateReads(const Accesses<Resource>& accesses, std::vector<uint8_t>& live, bool conditional)
	{
		// If a guarded overwrite is skipped, consumers still need the preceding writer.
		for (const auto& access : accesses)
		{
			if (!conditional || access.read) live[access.handle.index_] = access.read;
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
	void planBarriers(const CompiledRenderGraph& plan, const CompiledRenderGraph::AllocationPlan<Resource>& allocation,
		GraphBarrierPlan<Resource>& result, Accesses<Resource> RenderGraphPass::* accesses) const
	{
		const auto& schedule = plan.schedule_;
		constexpr auto uav = EResourceState::kUnorderedAccess;
		// Imports are deduplicated at declaration. Transients sharing a slot must
		// also share the state chain, even across different logical handles.
		const size_t slots = allocation.slots.size();
		std::vector<std::optional<size_t>> previous(slots + allocation.indices.size());
		result.steps_.reserve(allocation.indices.size());
		result.offsets_.reserve(schedule.size() + 1);
		for (size_t position = 0; position < schedule.size(); ++position)
		{
			// An execution boundary can decay buffers and changes the meaning of SRV states.
			if (plan.multiQueue() && position && plan.endsBatch(position - 1))
				std::ranges::fill(previous, std::nullopt);
			const auto& pass = passes_[schedule[position]];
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

	void placeAsyncPasses(CompiledRenderGraph& plan) const
	{
		auto& order = plan.schedule_;
		plan.steps_.resize(order.size());
		const auto conflict = [](const auto& first, const auto& second)
		{
			for (const auto& a : first)
				for (const auto& b : second)
					if (a.handle == b.handle && (a.write || b.write)) return true;
			return false;
		};
		for (size_t i = 0; i < order.size(); ++i)
		{
			const auto& pass = passes_[order[i]];
			if (!pass.overlap_target) continue;
			// Only move the opted-in pass. Check live accesses, since culling may
			// have removed intermediate writers from the original dependency chain.
			for (size_t j = i; j > 0; --j)
			{
				const auto& other = passes_[order[j - 1]];
				if ((other.group && !other.allow_async_crossing) || other.has_side_effects || other.queue != ECommandListType::kDirect ||
					conflict(pass.textures, other.textures) || conflict(pass.buffers, other.buffers) || conflict(pass.values, other.values)) break;
				if (!std::ranges::any_of(other.textures, [&](const auto& use) { return use.write && use.handle == *pass.overlap_target; })) continue;
				std::rotate(order.begin() + j - 1, order.begin() + i, order.begin() + i + 1);
				// Submit the independent draw before later reads can trigger a queue ownership wait.
				plan.steps_[j].signal = true;
				break;
			}
		}
	}

	void planQueues(CompiledRenderGraph& plan) const
	{
		for (size_t i = 0; i < plan.schedule_.size(); ++i)
		{
			auto& step = plan.steps_[i];
			step.queue = passes_[plan.schedule_[i]].queue;
			if (step.queue != ECommandListType::kDirect) plan.multi_queue_ = true;
		}
		if (!plan.multi_queue_) return;

		// Rebuild hazards from live uses. A culled overwrite may have hidden earlier readers.
		struct History
		{
			size_t writer = 0;
			GraphQueueClock readers{};
		};
		std::vector<History> textures(textures_.size()), buffers(buffers_.size()), values(values_.size());
		plan.texture_slots_.users.resize(textures.size());
		plan.buffer_slots_.users.resize(buffers.size());
		std::array<GraphQueueClock, 3> tails{};
		for (size_t i = 0; i < plan.schedule_.size(); ++i)
		{
			auto& step = plan.steps_[i];
			const auto q = static_cast<size_t>(step.queue);
			auto& clock = tails[q];
			const auto depend = [&](size_t token)
			{
				if (!token) return;
				auto& producer = plan.steps_[token - 1];
				const auto source = static_cast<size_t>(producer.queue);
				if (clock[source] >= token) return;
				step.waits[source] = token;
				for (size_t j = 0; j < clock.size(); ++j)
					clock[j] = std::max(clock[j], producer.completed[j]);
				clock[source] = token;
			};
			const auto visit = [&](const auto& accesses, auto& history, std::vector<GraphQueueClock>* users)
			{
				for (const auto& access : accesses)
				{
					const size_t id = access.handle.index_;
					auto& resource = history[id];
					depend(resource.writer);
					if (access.write)
					{
						for (auto reader : resource.readers) depend(reader);
						resource.readers = {};
						resource.writer = i + 1;
					}
					else resource.readers[q] = i + 1;
					if (users) (*users)[id][q] = i + 1;
				}
			};
			const auto& pass = passes_[plan.schedule_[i]];
			visit(pass.textures, textures, &plan.texture_slots_.users);
			visit(pass.buffers, buffers, &plan.buffer_slots_.users);
			visit(pass.values, values, nullptr);
			for (auto token : step.waits)
				if (token) plan.steps_[token - 1].signal = true;
			step.completed = clock;
			clock[q] = i + 1;
		}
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
			planAllocations(result, textures_, pass.textures, result.textures_, result.texture_slots_, position, result.schedule_.size() - 1);
			planAllocations(result, buffers_, pass.buffers, result.buffers_, result.buffer_slots_, position, result.schedule_.size() - 1);
		}
	}

	size_t describe(FrameProgram& program, const RenderGraphPass& pass,
		const TransientResourcePool& bindings, size_t position) const
	{
		const auto node = program.begin(pass.name, bool(pass.group), position,
			pass.textures.size() + pass.buffers.size() + pass.values.size(), pass.queue);
		const auto declare = [&](const auto& accesses, const auto& records, const auto& local)
		{
			for (const auto& access : accesses)
			{
				const size_t index = access.handle.index_;
				const auto& resource = records[index].resource;
				auto* value = local.bindings[index];
				const auto id = program.bind(*value, resource.name, &resource,
					resource.imported != nullptr);
				program.access(node, id, access.read, access.write, access.state);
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

	// Record in schedule order. Independent batches on different queues have no graph wait.
	class QueueExecution
	{
	public:
		QueueExecution(IRenderDevice& device, size_t count) : device_(device), signals_(count) {}

		// A failed signal or wait after partial submission cannot fall back to a
		// Direct-only retirement fence. Drain submitted work on this error path.
		bool failed()
		{
			device_.waitGpuIdle();
			return false;
		}

		bool begin(const GraphQueueStep& step)
		{
			// Wait on the precise producer, not a newer unrelated submission on that queue.
			for (const size_t token : step.waits)
			{
				if (!token) continue;
				const auto fence = signals_[token - 1];
				if (!fence.valid() || !device_.waitQueue(step.queue, fence).valid()) return false;
			}
			return true;
		}

		bool submit(const GraphQueueStep& step, size_t position)
		{
			auto fence = device_.executeCommandLists(step.queue);
			// A guarded batch can be empty. Forward its incoming dependencies.
			if (fence.empty()) fence = device_.signalQueue(step.queue);
			if (!fence.valid()) return false;
			tails_[static_cast<size_t>(step.queue)] = fence;
			signals_[position] = fence;
			return true;
		}

		bool join()
		{
			for (const auto fence : tails_)
			{
				if (!fence.valid() || fence.queue == ECommandListType::kDirect) continue;
				if (!device_.waitQueue(ECommandListType::kDirect, fence).valid()) return false;
			}
			// Preserve endFrame's submission contract even for Compute-only graphs.
			auto* tail = device_.acquireCommandList(ECommandListType::kDirect, "Render Graph retirement");
			return tail && device_.submitCommandList(*tail);
		}

	private:
		IRenderDevice& device_;
		std::array<QueueFence, 3> tails_{};
		std::vector<QueueFence> signals_;
	};

	bool run(const CompiledRenderGraph& plan, TransientResourcePool& bindings, FrameProgram* program) const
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
		bindings.cpu_only_ = true;
		std::vector<uint8_t> textures(plan.textureSlots().size() + textures_.size());
		std::vector<uint8_t> buffers(plan.bufferSlots().size() + buffers_.size());
		std::array<RecordingLane, kMaxRecordingWidth> lanes;
		for (auto& lane : lanes)
		{
			lane.scratch.textures = textures;
			lane.scratch.buffers = buffers;
		}
		// A previous Direct-only graph may still have pending producers. Publish
		// their resource timelines before any secondary queue can acquire imports.
		if (plan.multiQueue() && bindings.device_.executeCommandLists(ECommandListType::kDirect).value == kInvalidFenceValue) return false;
		QueueExecution queues(bindings.device_, plan.multiQueue() ? plan.schedule_.size() : 0);
		auto* jobs = bindings.device_.getPipelineJobs();
		const size_t width = jobs && !core::JobManager::isWorkerThread() ? recordingWidth() : 1;
		for (size_t i = 0; i < plan.schedule_.size();)
		{
			const auto& pass = passes_[plan.schedule_[i]];
			if (plan.multiQueue() && !queues.begin(plan.steps_[i])) return queues.failed();
			const auto begin = pass.raster_lists && program ? FrameProgram::Clock::now() : FrameProgram::Clock::time_point{};
			const size_t count = pass.raster_lists ? 1 : batchSize(plan, bindings, i, width);
			const size_t lists = pass.raster_lists && width > 1 ? std::clamp<size_t>(pass.raster_lists(), 1, width) : count;
			const bool recorded = lists == 1
				? recordPass(plan, bindings, program, i, lanes.front().scratch)
				: recordBatch(plan, bindings, program, i, std::span(lanes).first(lists), *jobs);
			if (!recorded) return queues.failed();
			if (pass.raster_lists && program) program->rasterTiming(lists, begin);
			i += count;
			if (plan.multiQueue() && plan.endsBatch(i - 1) && !queues.submit(plan.steps_[i - 1], i - 1)) return queues.failed();
		}
		if (plan.multiQueue() && !queues.join()) return queues.failed();
		return true;
	}

	static constexpr size_t kMaxRecordingWidth = 4;

	struct RecordingLane
	{
		GraphCommandScratch scratch;
		GraphRecordingLog log;
		ICommandList* commands = nullptr;
	};

	static size_t recordingWidth()
	{
		// Sample once per frame so A/B tools can alternate widths on a warm scene.
		char mode[8]{};
		size_t size = 0;
		if (getenv_s(&size, mode, sizeof(mode), "BOREAL_PARALLEL_RECORDING") == 0)
		{
			if (std::string_view(mode) == "off") return 1;
			if (std::string_view(mode) == "2") return 2;
		}
		return kMaxRecordingWidth;
	}

	size_t batchSize(const CompiledRenderGraph& plan, const TransientResourcePool& bindings, size_t start, size_t width) const
	{
		const size_t limit = std::min(width, plan.schedule_.size() - start);
		if (limit == 1) return 1;
		for (size_t i = 0; i < limit; ++i)
		{
			if (i && plan.multiQueue() && plan.endsBatch(start + i - 1)) return i;
			const auto& pass = passes_[plan.schedule_[start + i]];
			if (!pass.parallel_recording || pass.group || pass.condition || pass.has_side_effects) return std::max<size_t>(1, i);
			// Keep a contiguous schedule prefix. A conflict with any earlier
			// member closes this batch without moving work past the conflict.
			for (size_t j = 0; j < i; ++j)
			{
				const auto index = plan.schedule_[start + j];
				if (std::ranges::binary_search(pass.dependencies, index) || !disjointBindings(passes_[index], pass, bindings)) return i;
			}
		}
		return limit;
	}

	static bool disjointBindings(const RenderGraphPass& first, const RenderGraphPass& second, const TransientResourcePool& bindings)
	{
		// Even unrelated handles can alias after lifetime planning. Keep all
		// accesses to one physical state chain on the same recording thread.
		const auto disjoint = [](const auto& a, const auto& b, const auto& resources)
		{
			for (const auto& left : a)
				for (const auto& right : b)
					if (resources[left.handle.index_] == resources[right.handle.index_]) return false;
			return true;
		};
		return disjoint(first.textures, second.textures, bindings.textures_.bindings)
			&& disjoint(first.buffers, second.buffers, bindings.buffers_.bindings);
	}

	void recordCommands(const CompiledRenderGraph& plan, const TransientResourcePool& bindings, size_t position,
		ICommandList& commands, GraphCommandScratch& scratch, FrameProgram* program, size_t node, GraphRecordingLog* log = nullptr,
		size_t list_index = 0, size_t list_count = 1) const
	{
		const auto& pass = passes_[plan.schedule_[position]];
#ifdef BOREAL_PROFILING
		auto* details = !core::Profiler::isLocalTimingEnabled() ? nullptr :
			log ? &log->recording : program ? &program->addRecording(node) : nullptr;
		if (details)
		{
			const auto name = core::CpuTimeline::currentThreadName();
			details->thread = name.empty() ? "Owner" : name;
		}
		const CommandRecordingScope capture(details);
#endif
		RenderGraphContext context(commands, pass, bindings, program, node, scratch, log);
		context.list_index = list_index;
		context.list_count = list_count;
		// Only the first list owns the compiled state chains. Subsequent lists
		// require their local bindings through the render device access tracker.
		if (!list_index) context.prepare(plan.textureBarriers(position), plan.bufferBarriers(position));
		pass.execute(context);
		if (!list_index) context.finish(plan.textureBarriers(position), plan.bufferBarriers(position));
	}

	bool recordBatch(const CompiledRenderGraph& plan, TransientResourcePool& bindings, FrameProgram* program, size_t start,
		std::span<RecordingLane> lanes, core::JobManager& jobs) const
	{
		auto& device = bindings.device_;
		bindings.cpu_only_ = false;
		const bool split = bool(passes_[plan.schedule_[start]].raster_lists);
		const auto position = [=](size_t i) { return split ? start : start + i; };
		const auto passAt = [&](size_t i) -> const RenderGraphPass& { return passes_[plan.schedule_[position(i)]]; };
		const size_t list_count = split ? lanes.size() : 1;
		const size_t node = program ? describe(*program, passAt(0), bindings, start) : 0;
		// Acquire on the owner for GPU timing attribution. Each lane keeps its
		// own command allocator, binding log and scratch until the batch joins.
		for (size_t i = 0; i < lanes.size(); ++i)
		{
			lanes[i].commands = device.acquireCommandList(passAt(i).queue, passAt(i).name);
			if (!lanes[i].commands) return false;
		}

		{
			struct Join
			{
				std::array<core::JobHandle, kMaxRecordingWidth - 1> handles;
				~Join()
				{
					for (const auto& job : handles)
						if (job) job.wait();
				}
			} join;
			for (size_t i = 1; i < lanes.size(); ++i)
			{
				const auto record = [&, i]()
				{
					PROFILE_CPU("Record graph worker");
					auto& lane = lanes[i];
					recordCommands(plan, bindings, position(i), *lane.commands, lane.scratch, nullptr, 0,
						program ? &lane.log : nullptr, split ? i : 0, list_count);
				};
				auto& handle = join.handles[i - 1];
				handle = jobs.schedule(passAt(i).name, record);
				if (!handle) record();
			}
			PROFILE_CPU("Record graph owner");
			recordCommands(plan, bindings, start, *lanes.front().commands, lanes.front().scratch, program, node, nullptr, 0, list_count);
		}
		// Diagnostics and state publication follow the schedule, regardless of completion order.
		for (size_t i = 0; i < lanes.size(); ++i)
		{
			if (program)
			{
				const size_t index = !i || split ? node : describe(*program, passAt(i), bindings, start + i);
				if (i) lanes[i].log.replay(*program, index);
				const auto& step = plan.steps_[position(i)];
				program->trackList(index, *lanes[i].commands, step.waits, step.signal);
			}
			if (!device.submitCommandList(*lanes[i].commands)) return false;
		}
		return true;
	}

	bool recordPass(const CompiledRenderGraph& plan, TransientResourcePool& bindings, FrameProgram* program, size_t position,
		GraphCommandScratch& scratch) const
	{
		auto& device = bindings.device_;
		const auto& pass = passes_[plan.schedule_[position]];
		if (pass.condition && !pass.condition())
		{
			if (program) ++program->stats().guarded;
			return true;
		}
		const size_t node = program ? describe(*program, pass, bindings, position) : 0;
		if (pass.group)
		{
			pass.group();
			return !device.hasSubmissionFailure();
		}
		bindings.cpu_only_ = false;
		auto* commands = device.acquireCommandList(pass.queue, pass.name);
		if (!commands) return false;
		recordCommands(plan, bindings, position, *commands, scratch, program, node);
		if (program) program->trackList(node, *commands, plan.steps_[position].waits, plan.steps_[position].signal);
		return device.submitCommandList(*commands);
	}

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
