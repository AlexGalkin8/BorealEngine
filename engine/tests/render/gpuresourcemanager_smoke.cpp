#include "../../source/render/source/environmentlightingcache.hpp"
#include "../../source/render/source/rendergraph/framegraph.hpp"
#include "../../source/render/source/frametargetresize.hpp"
#include "../../source/render/source/rendergraph/rendergraph.hpp"
#include "../../source/render/source/rendergraph/transientresourcepool.hpp"
#include "../../source/render/source/resourcecache.hpp"
#include "../../source/render/source/rendermeshcache.hpp"

#include <engine/core/jobs/jobmanager.h>
#include <engine/core/utility/debugstats.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/interface/texturereadback.h>
#include <engine/render/interface/gpuresourcemanager.h>

#include <engine/scene/actor.h>
#include <engine/scene/foliage.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/scene.h>
#include <engine/scene/terrain.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <future>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

using Payload = std::array<uint32_t, 4>;


bool checkBudgetPressure(render::IRenderDevice& device)
{
	using namespace render;
	const auto before = device.getGpuAllocatorStatistics().gpu;
	auto& manager = device.getResourceManager();
	ResourceCache cache;
	std::shared_ptr<scene::ResourceManager> owner = scene::ResourceManager::create();
	constexpr uint64_t mib = 1024 * 1024;
	constexpr uint64_t budget = 100 * mib;

	// Use real GPU allocations with a synthetic budget. Do not force the adapter into paging.
	for (const char* name : { "first", "second" })
	{
		auto& geometry = cache.addModel(owner, name, {}).primitives[0];
		geometry.vertices = manager.createUniqueBuffer({ mib, 0, 0, EBufferUsage::kVertex }, EGpuMemoryGroup::kGeometry);
		geometry.indices = manager.createUniqueBuffer({ mib, 0, 0, EBufferUsage::kIndex }, EGpuMemoryGroup::kGeometry);
		if (!geometry.vertices || !geometry.indices) return false;
	}
	ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Budget pressure test");
	if (!commands) return false;
	if (!device.submitCommandList(*commands)) return false;
	const auto fence = device.executeDirectCommandLists();
	if (!fence) return false;
	device.waitForDirectQueue(fence);
	owner.reset();
	cache.retireScenes(fence);
	if (cache.trim({ 90 * mib - 1, budget, true }, device) || cache.trim({ budget, budget, false }, device)) return false;
	if (!cache.trim({ 90 * mib, budget, true }, device) || cache.getStats().models != 1 ||
		device.getGpuAllocatorStatistics().gpu.allocation_count != before.allocation_count + 2) return false;
	if (!cache.trim({ 91 * mib, budget, true }, device) || cache.getStats().evictions != 2) return false;
	const auto after = device.getGpuAllocatorStatistics().gpu;
	return before.allocation_bytes == after.allocation_bytes && before.allocation_count == after.allocation_count;
}


bool checkEnvironmentCache(render::IRenderDevice& device, const char* path)
{
	const auto before = device.getGpuAllocatorStatistics().gpu;
	{
		render::EnvironmentLightingCache cache(device.getResourceManager());
		const auto first = cache.getOrCreate(path);
		const auto* lut = cache.getSpecularBrdfLut();
		if (!first.radiance || !first.diffuse_irradiance || !first.specular_radiance || !lut) return false;

		if (!checkBudgetPressure(device)) return false;
		const auto hit = cache.getOrCreate(path);
		if (first.radiance != hit.radiance || first.diffuse_irradiance != hit.diffuse_irradiance ||
			first.specular_radiance != hit.specular_radiance || lut != cache.getSpecularBrdfLut()) return false;
		if (device.getGpuAllocatorStatistics().gpu.allocation_count != before.allocation_count + 4) return false;
	}
	const auto after = device.getGpuAllocatorStatistics().gpu;
	return after.allocation_count == before.allocation_count && after.allocation_bytes == before.allocation_bytes;
}


bool checkGpuAllocator(render::IRenderDevice& device)
{
	using namespace render;
	const auto before = device.getGpuAllocatorStatistics();
	{
		auto& resources = device.getResourceManager();
		constexpr size_t size = 256 * 1024;
		auto gpu = resources.createUniqueBuffer({ size, 0, 0, EBufferUsage::kVertex }, EGpuMemoryGroup::kGeometry);
		auto upload = resources.createUniqueBuffer({ size, 0, 0, EBufferUsage::kCopyUpload });
		auto readback = resources.createUniqueBuffer({ size, 0, 0, EBufferUsage::kCpuRead });
		ITexture::Desc desc{};
		desc.width = desc.height = 128;
		desc.format = ETextureFormat::kRGBA8_Unorm;
		desc.render_target = true;
		auto texture = resources.createUniqueTexture(desc, EGpuMemoryGroup::kFrame);
		if (!gpu || !upload || !readback || !texture) return false;

		const auto live = device.getGpuAllocatorStatistics();
		gpu->setName("Audit vertices");
		const auto entries = resources.getGpuMemoryBreakdown();
		uint64_t bytes = 0;
		bool saw_geometry = false;
		bool saw_frame = false;
		for (const auto& entry : entries)
		{
			bytes += entry.bytes;
			if (entry.id == upload->getID() || entry.id == readback->getID()) return false;
			if (entry.id == gpu->getID())
			{
				saw_geometry = entry.group == EGpuMemoryGroup::kGeometry && entry.name == "Audit vertices" && !entry.width;
			}
			if (entry.id == texture->getID())
			{
				saw_frame = entry.group == EGpuMemoryGroup::kFrame && entry.width == 128 && entry.height == 128;
			}
		}
		if (!saw_geometry || !saw_frame || bytes != live.gpu.allocation_bytes || entries.size() != live.gpu.allocation_count) return false;
		if (live.gpu.allocation_count != before.gpu.allocation_count + 2 ||
			live.upload.allocation_count != before.upload.allocation_count + 1 ||
			live.readback.allocation_count != before.readback.allocation_count + 1 ||
			live.total.allocation_count != before.total.allocation_count + 4 ||
			live.total.allocation_bytes < before.total.allocation_bytes + 3 * size + 128 * 128 * 4 ||
			live.total.block_count == 0 || live.total.block_bytes < live.total.allocation_bytes) return false;
	}

	// Empty blocks can stay reserved for reuse. Only live allocations must return to baseline.
	const auto after = device.getGpuAllocatorStatistics();
	return before.total.allocation_bytes == after.total.allocation_bytes && before.total.allocation_count == after.total.allocation_count;
}


bool checkGraphResources(render::ITexture& texture, render::IBuffer& buffer)
{
	using namespace render;
	GraphRecording diagnostic;
	FrameProgram program(diagnostic);
	program.track(texture, 0, 0, true);
	program.track(texture, 2, 2, true);
	const auto first = program.begin("Read", false, 0, 1);
	const auto id = program.bind(texture, "First", &texture, false);
	program.access(first, id, true, false);
	program.binding(first, texture, true);
	program.binding(program.begin("Gap", false, 1, 0), texture, false);
	program.binding(program.begin("Missing", false, 2, 0), texture, false);
	if (diagnostic.issues.size() != 3 || diagnostic.issues[0].reason != "Write declared read-only" ||
		diagnostic.issues[1].reason != "Outside compiled lifetime" || diagnostic.issues[2].reason != "Undeclared read") return false;

	static_assert(!std::is_convertible_v<GraphBufferHandle, GraphTextureHandle>);
	static_assert(!std::is_convertible_v<GraphTextureHandle, GraphBufferHandle>);

	RenderGraph graph;
	if (graph.getTexture({}) || graph.getBuffer({})) return false;

	auto desc = texture.getDesc();
	desc.width = 1920;
	desc.height = 1080;
	desc.render_target = true;
	const auto color = graph.createTexture("SceneColor", desc);
	const auto scratch = graph.createBuffer("Scratch", buffer.getDesc());
	const auto* color_info = graph.getTexture(color);
	const auto* scratch_info = graph.getBuffer(scratch);
	if (!color_info || color_info->imported || color_info->desc != desc || color_info->name != "SceneColor") return false;
	if (!scratch_info || scratch_info->imported || scratch_info->desc.size != buffer.getDesc().size) return false;

	// Equal descriptors and names do not imply shared contents.
	if (graph.createTexture("SceneColor", desc) == color || graph.createBuffer("Scratch", buffer.getDesc()) == scratch) return false;
	const auto input = graph.importTexture("Input", texture);
	const auto instances = graph.importBuffer("Instances", buffer);
	if (graph.importTexture("Input alias", texture) != input || graph.importBuffer("Alias", buffer) != instances) return false;
	const auto* input_info = graph.getTexture(input);
	const auto* instance_info = graph.getBuffer(instances);
	if (!input_info || input_info->imported != &texture || input_info->desc != texture.getDesc() || input_info->name != "Input") return false;
	if (!instance_info || instance_info->imported != &buffer || instances == scratch) return false;

	RenderGraph other;
	if (!other.getTexture(other.createTexture("Color", desc)) || !other.getBuffer(other.createBuffer("Data", buffer.getDesc()))) return false;
	if (other.getTexture(color) || other.getBuffer(scratch)) return false;

	graph.reset();
	const auto next_input = graph.importTexture("Next input", texture);
	const auto next_buffer = graph.importBuffer("Next buffer", buffer);
	return graph.getTexture(next_input) && graph.getBuffer(next_buffer) && !graph.getTexture(color) && !graph.getBuffer(scratch);
}


bool checkGraphPasses(render::IRenderDevice& device, render::IBuffer& buffer)
{
	using namespace render;
	RenderGraph graph;
	const GraphTextureHandle depth = graph.createTexture("Depth", {});
	const GraphTextureHandle color = graph.createTexture("Color", {});
	const GraphBufferHandle draws = graph.importBuffer("Draws", buffer);
	const GraphBufferHandle scratch = graph.createBuffer("Scratch", buffer.getDesc());
	int executions = 0;
	const auto execute = [&](RenderGraphContext&) { ++executions; };

	// A rejected pass must not leave a writer behind for either resource type.
	if (graph.addPass("Invalid", [&](RenderGraphBuilder& builder)
	{
		builder.write(depth);
		builder.read(scratch);
	}, execute)) return false;
	if (graph.addPass("No producer", [&](RenderGraphBuilder& builder) { builder.read(depth); }, execute)) return false;
	if (!graph.passes().empty()) return false;

	if (!graph.addPass("Depth Prepass", [&](RenderGraphBuilder& builder)
	{
		builder.read(draws);
		builder.write(depth);
	}, execute)) return false;
	if (!graph.addPass("GBuffer", [&](RenderGraphBuilder& builder)
	{
		builder.read(depth);
		builder.read(depth);
		builder.read(draws);
		builder.write(color);
		builder.write(scratch);
	}, execute)) return false;
	if (!graph.addPass("Depth reader", [&](RenderGraphBuilder& builder) { builder.read(depth); }, execute)) return false;
	if (!graph.addPass("Overwrite", [&](RenderGraphBuilder& builder)
	{
		builder.write(depth);
		builder.write(draws);
		builder.read(scratch);
		builder.write(color);
		builder.read(color);
	}, execute)) return false;
	if (!graph.addPass("Next reader", [&](RenderGraphBuilder& builder) { builder.read(depth); }, execute)) return false;
	if (!graph.addPass("Next writer", [&](RenderGraphBuilder& builder) { builder.write(color); }, execute)) return false;

	const auto passes = graph.passes();
	if (executions || passes.size() != 6 || passes[0].name != "Depth Prepass" || !passes[0].dependencies.empty()) return false;
	if (passes[1].textures.size() != 2 || passes[1].dependencies != std::vector<size_t>{ 0 }) return false;
	if (passes[2].dependencies != std::vector<size_t>{ 0 } || passes[3].dependencies != std::vector<size_t>{ 0, 1, 2 }) return false;
	if (passes[3].textures.size() != 2 || !passes[3].textures[1].read || !passes[3].textures[1].write) return false;
	if (passes[4].dependencies != std::vector<size_t>{ 3 } || passes[5].dependencies != std::vector<size_t>{ 3 }) return false;
	// Overwrite updates imported Draws. Its ordering dependency on Depth reader
	// must not keep that reader alive. Neither later access produces an output.
	const CompiledRenderGraph compiled = graph.compile();
	if (compiled.schedule() != std::vector<size_t>{ 0, 1, 3 } || executions != 0) return false;
	// Pass 3 now runs at position 2. The culled readers and writers cannot extend these intervals.
	if (compiled.lifetime(depth) != GraphResourceLifetime{ 0, 2 } || compiled.lifetime(draws) != GraphResourceLifetime{ 0, 2 }) return false;
	if (compiled.lifetime(color) != GraphResourceLifetime{ 1, 2 } || compiled.lifetime(scratch) != GraphResourceLifetime{ 1, 2 }) return false;

	TransientResourcePool pool(device);
	RenderGraph empty;
	if (empty.execute(compiled, pool) || !empty.execute(empty.compile(), pool)) return false;
	if (!graph.markOutput(color) || graph.execute(compiled, pool) || executions != 0) return false;

	graph.reset();
	const GraphTextureHandle next = graph.createTexture("Next", {});
	if (graph.addPass("Stale", [&](RenderGraphBuilder& builder) { builder.write(depth); }, execute)) return false;
	RenderGraph other;
	if (other.addPass("Foreign", [&](RenderGraphBuilder& builder) { builder.write(next); }, execute)) return false;
	if (!graph.passes().empty() || !other.passes().empty()) return false;

	const GraphBufferHandle input = graph.importBuffer("Input", buffer);
	const GraphBufferHandle alias = graph.importBuffer("Alias", buffer);
	if (!graph.addPass("Read imported", [&](RenderGraphBuilder& builder) { builder.read(input); }, execute)) return false;
	if (!graph.addPass("Replace", [&](RenderGraphBuilder& builder) { builder.write(alias); }, execute)) return false;
	if (!graph.addPass("Consume", [&](RenderGraphBuilder& builder) { builder.read(input); }, execute)) return false;
	return graph.passes()[0].dependencies.empty() && graph.passes()[1].dependencies == std::vector<size_t>{ 0 } &&
		graph.passes()[2].dependencies == std::vector<size_t>{ 1 };
}


bool checkGraphGroups(render::IRenderDevice& device, render::ITexture& output)
{
	using namespace render;
	RenderGraph graph;
	TransientResourcePool pool(device);
	const auto target = graph.importTexture("Output", output);
	const auto scratch = graph.createTexture("Scratch", output.getDesc());
	const auto draws = graph.createValue("Draws");
	const auto unused = graph.createValue("Unused");
	int order = 0;
	if (graph.addGroup("Missing producer", [&](RenderGraphBuilder& builder) { builder.read(draws); }, [] {})) return false;
	if (graph.addGroup("Unbound", [&](RenderGraphBuilder& builder) { builder.write(scratch); }, [] {})) return false;
	if (graph.addGroup("Unrecorded state", [&](RenderGraphBuilder& builder)
	{
		builder.read(target, EResourceState::kShaderResource);
	}, [] {})) return false;
	if (graph.addGroup("Unrecorded exit", [&](RenderGraphBuilder& builder)
	{
		builder.write(target);
		builder.finish(target, EResourceState::kPresent);
	}, [] {})) return false;
	if (!graph.addGroup("Cull", [&](RenderGraphBuilder& builder) { builder.write(draws); }, [&] { order = 1; })) return false;
	if (!graph.addGroup("Unused", [&](RenderGraphBuilder& builder) { builder.write(unused); }, [&] { order = -1; })) return false;
	if (!graph.addGroup("Skipped overwrite", [&](RenderGraphBuilder& builder)
	{
		builder.when([] { return false; });
		builder.write(draws);
	}, [&] { order = -1; })) return false;
	if (!graph.addGroup("Refine", [&](RenderGraphBuilder& builder)
	{
		builder.read(draws);
		builder.write(draws);
	}, [&] { order = order == 1 ? 2 : -1; })) return false;
	if (!graph.addPass("Draw", [&](RenderGraphBuilder& builder)
	{
		builder.read(draws);
		builder.write(target);
	}, [&](RenderGraphContext& context) { order = order == 2 && &context.getTexture(target) == &output ? 3 : -1; })) return false;
	const auto plan = graph.compile();
	if (plan.schedule() != std::vector<size_t>{ 0, 2, 3, 4 } || !graph.execute(plan, pool)) return false;
	const auto fence = device.executeDirectCommandLists();
	pool.recordSubmission(fence);
	if (fence) device.waitForDirectQueue(fence);
	graph.reset();
	return order == 3 && !graph.addGroup("Stale", [&](RenderGraphBuilder& builder) { builder.write(draws); }, [] {});
}


bool checkGraphCulling(render::ITexture& output)
{
	using namespace render;
	RenderGraph graph;
	if (!graph.compile().schedule().empty()) return false;
	const GraphTextureHandle color = graph.createTexture("Color", {});
	const GraphTextureHandle preview = graph.createTexture("Preview", {});
	const GraphBufferHandle tiles = graph.createBuffer("Tiles", {});
	const GraphBufferHandle stats = graph.createBuffer("Stats", {});
	if (graph.markOutput(color) || graph.markOutput(stats)) return false;
	const auto execute = [](RenderGraphContext&) {};

	if (!graph.addPass("Tiles", [&](RenderGraphBuilder& builder) { builder.write(tiles); }, execute)) return false;
	if (!graph.addPass("Lighting", [&](RenderGraphBuilder& builder)
	{
		builder.read(tiles);
		builder.write(color);
		builder.write(stats);
	}, execute)) return false;
	if (!graph.addPass("Debug", [&](RenderGraphBuilder& builder)
	{
		builder.read(color);
		builder.write(preview);
	}, execute)) return false;
	const CompiledRenderGraph unused = graph.compile();
	if (!unused.schedule().empty() || unused.lifetime(color) || unused.lifetime(tiles)) return false;
	if (!graph.markOutput(stats)) return false;
	const CompiledRenderGraph stats_only = graph.compile();
	if (stats_only.schedule() != std::vector<size_t>{ 0, 1 } || stats_only.lifetime(preview)) return false;
	if (stats_only.lifetime(tiles) != GraphResourceLifetime{ 0, 1 } || stats_only.lifetime(stats) != GraphResourceLifetime{ 1, 1 }) return false;
	// Lighting still writes Color even when Debug is culled. Recompiling must not change the first snapshot.
	if (!graph.markOutput(preview)) return false;
	const CompiledRenderGraph debug = graph.compile();
	if (debug.schedule() != std::vector<size_t>{ 0, 1, 2 } || debug.lifetime(preview) != GraphResourceLifetime{ 2, 2 }) return false;
	if (debug.lifetime(color) != GraphResourceLifetime{ 1, 2 } || stats_only.lifetime(color) != GraphResourceLifetime{ 1, 1 }) return false;

	graph.reset();
	const GraphTextureHandle target = graph.importTexture("Backbuffer", output);
	const GraphBufferHandle data = graph.createBuffer("Query input", {});
	if (graph.markOutput(color) || graph.markOutput(stats) || !graph.compile().schedule().empty()) return false;
	if (debug.lifetime(target) || debug.lifetime(data) || graph.compile().lifetime(target)) return false;
	if (!graph.addPass("Clear", [&](RenderGraphBuilder& builder) { builder.write(target); }, execute)) return false;
	if (!graph.addPass("Replace", [&](RenderGraphBuilder& builder) { builder.write(target); }, execute)) return false;
	if (!graph.addPass("Blend", [&](RenderGraphBuilder& builder)
	{
		builder.read(target);
		builder.write(target);
	}, execute)) return false;
	const CompiledRenderGraph blend = graph.compile();
	if (blend.schedule() != std::vector<size_t>{ 1, 2 } || blend.lifetime(target) != GraphResourceLifetime{ 0, 1 }) return false;
	if (blend.lifetime(data) || blend.lifetime(color) || blend.lifetime(tiles)) return false;

	if (!graph.addPass("Prepare query", [&](RenderGraphBuilder& builder) { builder.write(data); }, execute)) return false;
	if (!graph.addPass("Query", [&](RenderGraphBuilder& builder)
	{
		builder.read(data);
		builder.setSideEffect();
	}, execute)) return false;
	const std::vector<size_t> expected{ 1, 2, 3, 4 };
	const CompiledRenderGraph query = graph.compile();
	if (query.lifetime(data) != GraphResourceLifetime{ 2, 3 } || query.lifetime(target) != GraphResourceLifetime{ 0, 1 }) return false;
	return query.schedule() == expected && graph.compile().schedule() == expected && graph.passes().size() == 5;
}


bool checkGraphAllocations(render::IRenderDevice& device, render::ITexture& output, render::IBuffer& input)
{
	using namespace render;
	RenderGraph graph;
	const ITexture::Desc texture_desc{ 128, 128, 1, 1, ETextureFormat::kRGBA8_Unorm, true };
	const IBuffer::Desc buffer_desc{ 1024, 0, 4, EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess };
	const auto execute = [](RenderGraphContext&) {};

	// Declare the last pair first. Each resource touches its neighbor at one pass.
	const auto c = graph.createTexture("C", texture_desc);
	const auto z = graph.createBuffer("Z", buffer_desc);
	const auto a = graph.createTexture("A", texture_desc);
	const auto x = graph.createBuffer("X", buffer_desc);
	const auto b = graph.createTexture("B", texture_desc);
	const auto y = graph.createBuffer("Y", buffer_desc);
	const auto unused = graph.createTexture("Unused", texture_desc);
	const auto dead = graph.createBuffer("Dead", buffer_desc);
	const auto external = graph.importBuffer("Input", input);
	const auto target = graph.importTexture("Output", output);
	if (!graph.addPass("Start", [&](RenderGraphBuilder& builder)
	{
		builder.read(external);
		builder.write(a);
		builder.write(x);
	}, execute)) return false;
	if (!graph.addPass("Middle", [&](RenderGraphBuilder& builder)
	{
		builder.read(a);
		builder.read(x);
		builder.write(b);
		builder.write(y);
	}, execute)) return false;
	if (!graph.addPass("Culled", [&](RenderGraphBuilder& builder) { builder.write(dead); }, execute)) return false;
	if (!graph.addPass("End", [&](RenderGraphBuilder& builder)
	{
		builder.read(b);
		builder.read(y);
		builder.write(c);
		builder.write(z);
	}, execute)) return false;
	if (!graph.addPass("Present", [&](RenderGraphBuilder& builder)
	{
		builder.read(c);
		builder.read(z);
		builder.write(target);
	}, execute)) return false;

	const CompiledRenderGraph plan = graph.compile();
	if (plan.textureSlots().size() != 2 || plan.bufferSlots().size() != 2) return false;
	if (plan.slot(a) != 0 || plan.slot(b) != 1 || plan.slot(c) != 0) return false;
	if (plan.slot(x) != 0 || plan.slot(y) != 1 || plan.slot(z) != 0) return false;
	if (plan.slot(target) || plan.slot(external) || plan.slot(unused) || plan.slot(dead)) return false;
	if (plan.textureSlots()[0].desc != texture_desc || plan.bufferSlots()[0].desc != buffer_desc) return false;
	TransientResourcePool pool(device);
	const auto before = device.getGpuAllocatorStatistics().gpu;
	if (!pool.allocate(plan) || pool.allocate(plan)) return false;
	if (pool.getTexture(target) != &output || pool.getBuffer(external) != &input || pool.getTexture(unused) || pool.getBuffer(dead)) return false;
	if (!pool.getBuffer(x) || !pool.getBuffer(y) || pool.getBuffer(x) != pool.getBuffer(z) || pool.getBuffer(x) == pool.getBuffer(y)) return false;
	if (device.getGpuAllocatorStatistics().gpu.allocation_count != before.allocation_count + 4) return false;
	pool.discardRecording();
	if (pool.getBuffer(x) || pool.getTexture(a)) return false;
	pool.trim();
	if (device.getGpuAllocatorStatistics().gpu.allocation_count != before.allocation_count) return false;
	if (!graph.markOutput(a) || !graph.markOutput(x)) return false;
	const CompiledRenderGraph pinned = graph.compile();
	if (pinned.textureSlots().size() != 3 || pinned.bufferSlots().size() != 3) return false;
	if (pinned.textureSlots()[0].reserved_through != 3 || pinned.bufferSlots()[0].reserved_through != 3) return false;
	if (pinned.lifetime(a) != GraphResourceLifetime{ 0, 1 } || plan.slot(a) != plan.slot(c)) return false;

	graph.reset();
	ITexture::Desc uav = texture_desc;
	uav.unordered_access = true;
	IBuffer::Desc wide = buffer_desc;
	wide.stride = 8;
	const auto first = graph.createTexture("First", texture_desc);
	const auto second = graph.createTexture("Second", uav);
	const auto narrow = graph.createBuffer("Narrow", buffer_desc);
	const auto large = graph.createBuffer("Wide", wide);
	const IBuffer::Desc upload_desc{ 1024, 0, 0, EBufferUsage::kCopyUpload };
	const auto upload_a = graph.createBuffer("Upload A", upload_desc);
	const auto upload_b = graph.createBuffer("Upload B", upload_desc);
	const auto write = [&](GraphTextureHandle texture, GraphBufferHandle buffer, GraphBufferHandle upload)
	{
		return graph.addPass("Independent", [&](RenderGraphBuilder& builder)
		{
			builder.write(texture);
			builder.write(buffer);
			builder.write(upload);
			builder.setSideEffect();
		}, execute);
	};
	if (!write(first, narrow, upload_a) || !write(second, large, upload_b)) return false;
	const CompiledRenderGraph separate = graph.compile();
	if (separate.slot(a) || plan.slot(first) || separate.slot(x) || plan.slot(narrow)) return false;
	return separate.textureSlots().size() == 2 && separate.bufferSlots().size() == 4 &&
		separate.slot(first) != separate.slot(second) && separate.slot(narrow) != separate.slot(large) &&
		separate.slot(upload_a) != separate.slot(upload_b);
}


bool checkGraphDirectReuse(render::IRenderDevice& device)
{
	using namespace render;
	TransientResourcePool pool(device, EGpuMemoryGroup::kFrame, TransientResourcePool::Reuse::kDirectQueue);
	RenderGraph graph;
	const auto atlas = graph.createTexture("Atlas", { 64, 64, 1, 1, ETextureFormat::kRGBA8_Unorm, true });
	uint64_t id = 0;
	bool reused = false;
	int reads = 0;
	if (!graph.addPass("Clear atlas", [&](RenderGraphBuilder& builder)
	{
		builder.write(atlas, EResourceState::kRenderTarget);
	}, [&](RenderGraphContext& context)
	{
		ITexture& texture = context.getTexture(atlas);
		reused = id == texture.getID();
		id = texture.getID();
		context.commands.clearRenderTarget(texture, 1.f, 0.f, 0.f, 1.f);
	})) return false;
	if (!graph.addGroup("Consume atlas", [&](RenderGraphBuilder& builder)
	{
		builder.read(atlas);
		builder.setSideEffect();
	}, [&] { ++reads; })) return false;
	const auto plan = graph.compile();
	FenceValue fence = 0;
	for (int i = 0; i < 2; ++i)
	{
		if (!graph.execute(plan, pool)) return false;
		fence = device.executeDirectCommandLists();
		if (!fence) return false;
		pool.recordSubmission(fence);
	}
	device.waitForDirectQueue(fence);
	return reused && reads == 2;
}


bool checkFrameRetry(render::IRenderDevice& device)
{
	using namespace render;
	TransientResourcePool pool(device);
	FrameRecording recording(pool);
	const ITexture::Desc desc{ 32, 32, 1, 1, ETextureFormat::kRGBA8_Unorm, true };
	const auto before = device.getGpuAllocatorStatistics().gpu.allocation_count;
	bool ran = false;
	RenderGraph skipped;
	if (!skipped.addPass("No commands", [](RenderGraphBuilder& builder)
	{
		builder.when([] { return false; });
		builder.setSideEffect();
	}, [&](RenderGraphContext&) { ran = true; }) || !skipped.executeFrame(recording) || ran) return false;
	pool.recordSubmission(0);
	const auto attempt = [&](bool fail)
	{
		RenderGraph graph;
		const auto texture = graph.createTexture("Retry target", desc);
		const auto invalid = graph.createBuffer("Empty scratch", {});
		if (!graph.addPass("Retry", [&](RenderGraphBuilder& builder)
		{
			builder.write(texture);
			if (fail) builder.write(invalid);
			builder.setSideEffect();
		}, [&](RenderGraphContext&) { ran = true; })) return false;
		return graph.executeFrame(recording);
	};
	// Force failure after binding the texture. The retry must reuse that exact slot.
	if (attempt(true) || ran || device.getGpuAllocatorStatistics().gpu.allocation_count != before + 1) return false;
	if (!attempt(false) || !ran || device.getGpuAllocatorStatistics().gpu.allocation_count != before + 1) return false;
	const auto fence = device.executeDirectCommandLists();
	pool.recordSubmission(fence);
	if (fence) device.waitForDirectQueue(fence);
	return true;
}


bool checkFrameProgram(render::IRenderDevice& device)
{
	using namespace render;
	TransientResourcePool pool(device, EGpuMemoryGroup::kFrame, TransientResourcePool::Reuse::kDirectQueue);
	GraphRecording report;
	FrameRecording recording(pool, &report);
	recording.beginDeclaration();
	RenderGraph parent;
	const ITexture::Desc scratch_desc{ 64, 64, 1, 1, ETextureFormat::kRGBA8_Unorm, true };
	const auto initial = parent.createTexture("Initial scratch", scratch_desc, EGpuMemoryGroup::kGI);
	uint64_t initial_id = 0;
	uint64_t scratch_ids[2]{};
	ITexture* outputs[2]{};
	bool recorded = true;
	const auto before = device.getGpuAllocatorStatistics().gpu.allocation_count;
	const ITexture::Desc intermediate{ 32, 32, 1, 1, ETextureFormat::kRGBA8_Unorm, true };
	const auto shared_handle = parent.createTexture("Shared", intermediate, EGpuMemoryGroup::kGI);
	const auto unused = parent.createTexture("Unused", { 128, 128, 1, 1, ETextureFormat::kRGBA8_Unorm, true });
	const auto buffer = parent.createBuffer("Unused data", { 1024, 0, 4, EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
	bool entered_dead_pass = false;
	if (!parent.addPass("Overwritten", [&](RenderGraphBuilder& builder)
	{
		builder.write(shared_handle, EResourceState::kRenderTarget);
		builder.write(unused, EResourceState::kRenderTarget);
		builder.write(buffer, EResourceState::kUnorderedAccess);
	}, [&](RenderGraphContext&) { entered_dead_pass = true; })) return false;
	const auto rejected = parent.createValue("Unused result");
	if (!parent.addGroup("Unused branch", [&](RenderGraphBuilder& builder)
	{
		builder.read(unused);
		builder.read(buffer);
		builder.write(rejected);
	}, [&] { entered_dead_pass = true; })) return false;

	ITexture* shared = nullptr;
	if (!parent.addPass("Producer", [&](RenderGraphBuilder& builder)
	{
		builder.write(shared_handle, EResourceState::kRenderTarget);
		builder.write(initial, EResourceState::kRenderTarget);
	}, [&](RenderGraphContext& context)
	{
		initial_id = context.getTexture(initial).getID();
		shared = &context.getTexture(shared_handle);
		context.commands.clearRenderTarget(*shared, 0.f, 0.f, 1.f, 1.f);
	})) return false;
	bool skip_fallback = false;
	if (!parent.addGroup("Prepare lighting", [&](RenderGraphBuilder& builder)
	{
		builder.read(shared_handle);
		builder.setSideEffect();
	}, [&]
	{
		skip_fallback = true;
		recorded &= !parent.addPass("Late insertion", [](RenderGraphBuilder&) {}, [](RenderGraphContext&) {});
	})) return false;
	if (!parent.addPass("Guarded fallback", [&](RenderGraphBuilder& builder)
	{
		builder.when([&] { return !skip_fallback; });
		builder.setSideEffect();
	}, [&](RenderGraphContext&) { entered_dead_pass = true; })) return false;
	for (unsigned i = 0; i < 2; ++i)
	{
		const auto discarded = parent.createTexture("Discarded", { 96, 96, 1, 1, ETextureFormat::kRGBA8_Unorm, true });
		recorded &= parent.addPass("Dead lighting", [&](RenderGraphBuilder& builder)
		{
			builder.write(discarded);
		}, [&](RenderGraphContext&) { entered_dead_pass = true; });
		const auto scratch = parent.createTexture("Scratch", scratch_desc, EGpuMemoryGroup::kGI);
		const auto output = parent.createTexture("Lighting", scratch_desc, EGpuMemoryGroup::kGI);
		recorded &= parent.addPass("Trace", [&](RenderGraphBuilder& builder)
		{
			builder.read(shared_handle, EResourceState::kShaderResource);
			builder.write(scratch, EResourceState::kRenderTarget);
		}, [&, scratch, i](RenderGraphContext& context)
		{
			auto& target = context.getTexture(scratch);
			scratch_ids[i] = target.getID();
			context.commands.clearRenderTarget(target, 0.f, 0.f, 0.f, 1.f);
		});
		recorded &= parent.addPass("Resolve", [&](RenderGraphBuilder& builder)
		{
			builder.read(scratch, EResourceState::kShaderResource);
			builder.write(output, EResourceState::kRenderTarget);
		}, [&, output, i](RenderGraphContext& context)
		{
			outputs[i] = &context.getTexture(output);
			context.commands.clearRenderTarget(context.getTexture(output), 0.f, 1.f, 0.f, 1.f);
		});
		recorded &= parent.markOutput(output);
	}
	if (!parent.addPass("Final consumer", [&](RenderGraphBuilder& builder)
	{
		builder.read(shared_handle);
		builder.setSideEffect();
	}, [&](RenderGraphContext& context)
	{
		recorded &= outputs[0] && outputs[1] && &context.getTexture(shared_handle) == shared;
	})) return false;
	if (!parent.executeFrame(recording) || entered_dead_pass || parent.passes().size() != 12) return false;
	// Shared, one reused scratch slot and two distinct exports.
	if (device.getGpuAllocatorStatistics().gpu.allocation_count != before + 4) return false;
	const auto fence = device.executeDirectCommandLists();
	if (!fence) return false;
	pool.recordSubmission(fence);
	device.waitForDirectQueue(fence);
	return recorded && outputs[0] && outputs[1] && outputs[0] != outputs[1] &&
		initial_id == scratch_ids[0] && scratch_ids[0] == scratch_ids[1] &&
		report.issues.empty() && report.stats.guarded == 1 && report.stats.logical_count == 6 && report.stats.slot_count == 4 &&
		report.culled == 4 && report.nodes.size() == 7 && report.nodes.back().name == "Final consumer" && report.nodes[0].name == "Producer" &&
		report.resources.size() == 6 && report.resources[0].last == 6 && report.resources[1].last == 0 && report.resources[2].last == 3;
}


bool checkGraphPhysicalTextures(render::IRenderDevice& device)
{
	using namespace render;
	RenderGraph graph;
	const ITexture::Desc desc{ 128, 128, 1, 1, ETextureFormat::kRGBA8_Unorm, true };
	const auto a = graph.createTexture("A", desc);
	const auto b = graph.createTexture("B", desc);
	const auto c = graph.createTexture("C", desc);
	const std::array handles{ a, b, c };
	std::array<std::unique_ptr<ITextureReadback>, 3> copies;
	std::array<uint64_t, 3> ids{};
	size_t recorded = 0;
	bool valid = true;
	for (size_t i = 0; i < handles.size(); ++i)
	{
		if (!graph.addPass("Graph color", [&](RenderGraphBuilder& builder)
		{
			if (i) builder.read(handles[i - 1], EResourceState::kCopySrc);
			builder.write(handles[i], EResourceState::kRenderTarget);
		}, [&, i](RenderGraphContext& context)
		{
			valid &= recorded++ == i;
			if (i == 2) valid &= !context.tryGetTexture(a);
			if (i && copies[i - 1]) device.copyTextureToReadback(context.commands, context.getTexture(handles[i - 1]), *copies[i - 1]);
			ITexture& texture = context.getTexture(handles[i]);
			ids[i] = texture.getID();
			copies[i] = device.createTextureReadback(texture);
			context.commands.clearRenderTarget(texture, i == 0 ? 1.f : 0.f, i == 1 ? 1.f : 0.f, i == 2 ? 1.f : 0.f, 1.f);
		})) return false;
	}
	if (!graph.addPass("Culled", [a](RenderGraphBuilder& builder) { builder.read(a); }, [&](RenderGraphContext&) { valid = false; })) return false;
	if (!graph.addPass("Read C", [c](RenderGraphBuilder& builder)
	{
		builder.read(c, EResourceState::kCopySrc);
		builder.setSideEffect();
	}, [&](RenderGraphContext& context)
	{
		if (copies[2]) device.copyTextureToReadback(context.commands, context.getTexture(c), *copies[2]);
	})) return false;

	TransientResourcePool pool(device);
	const CompiledRenderGraph plan = graph.compile();
	const auto before = device.getGpuAllocatorStatistics().gpu;
	if (!graph.execute(plan, pool)) return false;
	const auto live = device.getGpuAllocatorStatistics().gpu;
	const FenceValue fence = device.executeDirectCommandLists();
	if (!fence) return false;
	pool.recordSubmission(fence);
	device.waitForDirectQueue(fence);
	if (pool.getTexture(a) || !valid || recorded != 3 || ids[0] == ids[1] || ids[0] != ids[2]) return false;
	if (live.allocation_count != before.allocation_count + 2) return false;
	for (size_t i = 0; i < copies.size(); ++i)
	{
		if (!copies[i]) return false;
		const auto mapping = copies[i]->map();
		if (!mapping.data) return false;
		unsigned char expected[4] = { 0, 0, 0, 255 };
		expected[i] = 255;
		const bool matches = std::memcmp(mapping.data, expected, sizeof(expected)) == 0;
		copies[i]->unmap();
		if (!matches) return false;
	}

	if (!pool.allocate(plan) || pool.getTexture(a)->getID() != ids[0] || pool.getTexture(b)->getID() != ids[1]) return false;
	const auto warm = device.getGpuAllocatorStatistics().gpu;
	std::printf("Graph textures A/B/C IDs %llu/%llu/%llu, DEFAULT allocations %u -> %u -> %u, delta %llu bytes, RGB readbacks OK\n",
		ids[0], ids[1], ids[2], before.allocation_count, live.allocation_count,
		warm.allocation_count, live.allocation_bytes - before.allocation_bytes);
	if (warm.allocation_count != live.allocation_count || warm.allocation_bytes != live.allocation_bytes) return false;
	pool.discardRecording();

	// Control: preserving A until the end prevents C from taking its slot.
	if (!graph.markOutput(a) || !pool.allocate(graph.compile())) return false;
	const auto pinned = device.getGpuAllocatorStatistics().gpu;
	if (!pool.getTexture(c) || pool.getTexture(a) == pool.getTexture(c) || pinned.allocation_count != before.allocation_count + 3) return false;
	pool.discardRecording();
	pool.trim();
	const auto after = device.getGpuAllocatorStatistics().gpu;
	std::printf("Graph pinned A: %u allocations, delta %llu bytes, after trim %u\n",
		pinned.allocation_count, pinned.allocation_bytes - before.allocation_bytes, after.allocation_count);
	return after.allocation_count == before.allocation_count && after.allocation_bytes == before.allocation_bytes;
}


bool checkAsyncPlacement(bool conflict)
{
	using namespace render;
	RenderGraph graph;
	const auto depth = graph.createTexture("Depth", {});
	const auto atlas = graph.createTexture("Atlas", {});
	const auto resolved = graph.createTexture("Resolved", {});
	const auto hierarchy = graph.createTexture("Hierarchy", {});
	const auto hits = graph.createBuffer("Hits", {});
	const auto receivers = graph.createValue("Receivers");
	const auto noop = [](RenderGraphContext&) {};
	if (!graph.addPass("Depth", [&](RenderGraphBuilder& pass) { pass.write(depth); }, noop)) return false;
	if (!graph.addPass("Shadow draw", [&](RenderGraphBuilder& pass) { pass.write(atlas); }, noop)) return false;
	if (!graph.addPass("Resolve", [&](RenderGraphBuilder& pass)
	{
		pass.read(atlas);
		if (conflict) pass.write(depth);
		pass.read(depth);
		pass.write(resolved);
	}, noop)) return false;
	if (!graph.addGroup("Receivers", [&](RenderGraphBuilder& pass)
	{
		pass.allowAsyncCrossing();
		pass.read(resolved);
		pass.write(receivers);
	}, [] {})) return false;
	if (!graph.addPass("Hierarchy", [&](RenderGraphBuilder& pass)
	{
		pass.setQueue(ECommandListType::kCompute);
		pass.allowParallelRecording();
		pass.overlapWithWriter(atlas);
		pass.read(depth);
		pass.write(hierarchy);
	}, noop)) return false;
	if (!graph.addPass("Closest hits", [&](RenderGraphBuilder& pass)
	{
		pass.setQueue(ECommandListType::kCompute);
		pass.allowParallelRecording();
		pass.overlapWithWriter(atlas);
		pass.when([] { return true; });
		pass.read(hierarchy);
		pass.write(hits);
	}, noop)) return false;
	if (!graph.addPass("Shade", [&](RenderGraphBuilder& pass)
	{
		pass.read(hits);
		pass.read(receivers);
		pass.setSideEffect();
	}, noop)) return false;
	const auto plan = graph.compile();
	if (conflict) return plan.schedule() == std::vector<size_t>{ 0, 1, 2, 3, 4, 5, 6 };
	return plan.schedule() == std::vector<size_t>{ 0, 4, 5, 1, 2, 3, 6 } && !plan.endsBatch(1) &&
		plan.endsBatch(3) && !plan.queueSteps()[3].hasWaits() && plan.queueSteps()[6].waits[1] == 3;
}


bool checkGraphQueuePlan()
{
	using namespace render;
	using Queue = ECommandListType;
	using State = EResourceState;
	RenderGraph graph;
	ITexture::Desc desc{};
	desc.width = desc.height = 8;
	desc.format = ETextureFormat::kRGBA8_Unorm;
	desc.render_target = true;
	const IBuffer::Desc storage{ 16, 0, 0, EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess };
	const auto color = graph.createTexture("Color", desc);
	const auto data = graph.createBuffer("Data", storage);
	const auto a = graph.createValue("Compute done");
	const auto b = graph.createValue("Copy done");
	const auto noop = [](RenderGraphContext&) {};
	if (graph.addPass("Invalid Copy", [&](RenderGraphBuilder& pass)
	{
		pass.setQueue(Queue::kCopy);
		pass.write(data, State::kUnorderedAccess);
	}, noop)) return false;
	if (graph.addPass("Invalid Compute", [&](RenderGraphBuilder& pass)
	{
		pass.setQueue(Queue::kCompute);
		pass.write(color, State::kRenderTarget);
	}, noop)) return false;
	if (!graph.addPass("Produce", [&](RenderGraphBuilder& pass)
	{
		pass.write(color, State::kRenderTarget);
		pass.write(data, State::kUnorderedAccess);
	}, noop)) return false;
	if (!graph.addPass("Compute reader", [&](RenderGraphBuilder& pass)
	{
		pass.setQueue(Queue::kCompute);
		pass.read(color, State::kShaderResource);
		pass.read(data, State::kShaderResource);
		pass.write(a);
	}, noop)) return false;
	if (!graph.addPass("Copy reader", [&](RenderGraphBuilder& pass)
	{
		pass.setQueue(Queue::kCopy);
		pass.read(color, State::kCopySrc);
		pass.read(data, State::kCopySrc);
		pass.write(b);
	}, noop)) return false;

	// The last reader in declaration order is Copy. Joining it alone does not retire Compute.
	const auto busy_color = graph.createTexture("Overlap", desc);
	const auto busy_data = graph.createBuffer("Overlap", storage);
	const auto next_color = graph.createTexture("Reuse", desc);
	const auto next_data = graph.createBuffer("Reuse", storage);
	if (!graph.addPass("Join Copy", [&](RenderGraphBuilder& pass)
	{
		pass.read(b);
		pass.write(busy_color);
		pass.write(busy_data);
		pass.setSideEffect();
	}, noop)) return false;
	if (!graph.addPass("Join Compute", [&](RenderGraphBuilder& pass)
	{
		pass.read(a);
		pass.write(next_color);
		pass.write(next_data);
		pass.setSideEffect();
	}, noop)) return false;
	const auto plan = graph.compile();
	const auto steps = plan.queueSteps();
	if (!plan.multiQueue() || steps.size() != 5 || !steps[0].signal || steps[1].waits != GraphQueueClock{ 1, 0, 0 } ||
		steps[2].waits != GraphQueueClock{ 1, 0, 0 } || steps[3].waits != GraphQueueClock{ 0, 0, 3 } ||
		steps[4].waits != GraphQueueClock{ 0, 2, 0 }) return false;
	if (plan.textureSlots().size() != 2 || plan.bufferSlots().size() != 2 ||
		plan.slot(color) == plan.slot(busy_color) || plan.slot(data) == plan.slot(busy_data) ||
		plan.slot(color) != plan.slot(next_color) || plan.slot(data) != plan.slot(next_data)) return false;

	// A Direct alias must not erase earlier Compute or Copy access to its physical slot.
	if (!plan.slot(color) || !plan.slot(data) || !plan.slot(busy_color) || !plan.slot(busy_data) ||
		plan.textureSlots()[*plan.slot(color)].direct_only || plan.bufferSlots()[*plan.slot(data)].direct_only ||
		!plan.textureSlots()[*plan.slot(busy_color)].direct_only || !plan.bufferSlots()[*plan.slot(busy_data)].direct_only) return false;

	// A dead overwrite hides the earlier reader in the unculled dependency list.
	graph.reset();
	const auto buffer = graph.createBuffer("Overwrite", storage);
	if (!graph.addPass("Initial", [&](RenderGraphBuilder& pass) { pass.write(buffer); }, noop)) return false;
	if (!graph.addPass("Read", [&](RenderGraphBuilder& pass)
	{
		pass.setQueue(Queue::kCompute);
		pass.read(buffer);
		pass.setSideEffect();
	}, noop)) return false;
	if (!graph.addPass("Dead", [&](RenderGraphBuilder& pass) { pass.write(buffer); }, noop)) return false;
	if (!graph.addPass("Replace", [&](RenderGraphBuilder& pass)
	{
		pass.write(buffer);
		pass.setSideEffect();
	}, noop)) return false;
	const auto culled = graph.compile();
	return culled.schedule() == std::vector<size_t>{ 0, 1, 3 } && culled.queueSteps()[2].waits == GraphQueueClock{ 0, 2, 0 };
}


bool checkMultiQueueGraph(render::IRenderDevice& device)
{
	using namespace render;
	using Queue = ECommandListType;
	using State = EResourceState;
	if (!checkGraphQueuePlan() || !checkAsyncPlacement(false) || !checkAsyncPlacement(true)) return false;
	TransientResourcePool pool(device, EGpuMemoryGroup::kFrame, TransientResourcePool::Reuse::kDirectQueue);
	RenderGraph graph;
	const auto data = graph.createBuffer("Graph data", { 16, 0, 0, EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess });
	auto readback = device.getResourceManager().createUniqueBuffer({ 16, 0, 0, EBufferUsage::kCpuRead });
	if (!readback) return false;
	const auto output = graph.importBuffer("Result", *readback);
	ITexture::Desc desc{};
	desc.width = desc.height = 4;
	desc.format = ETextureFormat::kRGBA8_Unorm;
	desc.render_target = true;
	const auto color = graph.createTexture("Graph target", desc);
	constexpr uint32_t value = 0xabcd1234;
	bool cleared = false;
	bool skipped = true;
#ifdef BOREAL_PROFILING
	bool copy_timestamps = false;
#endif
	if (!graph.addPass("Direct producer", [&](RenderGraphBuilder& pass)
	{
		pass.write(color, State::kRenderTarget);
		pass.write(data, State::kUnorderedAccess);
		pass.setSideEffect();
	}, [&](RenderGraphContext& ctx)
	{
		ctx.commands.clearRenderTarget(ctx.getTexture(color), 0, 0, 0, 0);
		cleared = ctx.commands.clearBufferUavUint(ctx.getBuffer(data), 0);
	})) return false;
	if (!graph.addPass("Compute producer", [&](RenderGraphBuilder& pass)
	{
		pass.setQueue(Queue::kCompute);
		pass.read(color, State::kShaderResource);
		pass.write(data, State::kUnorderedAccess);
	}, [&](RenderGraphContext& ctx)
	{
		cleared = cleared && ctx.commands.clearBufferUavUint(ctx.getBuffer(data), value);
	})) return false;
	if (!graph.addPass("Skipped overwrite", [&](RenderGraphBuilder& pass)
	{
		pass.when([] { return false; });
		pass.write(data, State::kUnorderedAccess);
	}, [&](RenderGraphContext&) { skipped = false; })) return false;
	if (!graph.addPass("Copy result", [&](RenderGraphBuilder& pass)
	{
		pass.setQueue(Queue::kCopy);
		pass.read(data, State::kCopySrc);
		pass.write(output);
	}, [&](RenderGraphContext& ctx)
	{
#ifdef BOREAL_PROFILING
		const auto probe = ctx.commands.beginTimeQuery();
		copy_timestamps = probe.isValid();
		if (copy_timestamps) ctx.commands.endTimeQuery(probe);
#endif
		ctx.commands.copyBufferToReadback(ctx.getBuffer(data), ctx.getBuffer(output), 16);
	})) return false;
	const auto plan = graph.compile();
	if (plan.schedule().size() != 4 || plan.queueSteps()[2].waits[1] != 2 || plan.queueSteps()[3].waits[0] != 3 ||
		plan.bufferBarriers(1).front().action != EGraphBarrier::kRequire) return false;
#ifdef BOREAL_PROFILING
	const bool was_enabled = core::Profiler::isLocalTimingEnabled();
	core::Profiler::setLocalTimingEnabled(true);
	const core::GpuTimingFrameScope timing;
#endif
	GraphRecording diagnostics;
	FrameRecording recording(pool, &diagnostics);
	recording.beginDeclaration();
	if (!graph.executeFrame(recording)) return false;
	const auto fence = device.executeDirectCommandLists();
	pool.recordSubmission(fence);
	if (!fence || !device.waitForFence({ Queue::kDirect, fence })) return false;
	if (diagnostics.nodes.size() != 3) return false;
#ifdef BOREAL_PROFILING
	device.collectGpuTimings();
	core::Profiler::setLocalTimingEnabled(was_enabled);
	const auto frame = core::GpuTimingFrameScope::getCurrent();
	if (!frame->tryRead() || !diagnostics.list_timings || diagnostics.list_timings->size() != 3) return false;
#endif
	constexpr std::array queues{ Queue::kDirect, Queue::kCompute, Queue::kCopy };
	for (size_t i = 0; i < queues.size(); ++i)
	{
		const auto& node = diagnostics.nodes[i];
		const size_t slot = i == 2 ? 3 : i; // The disabled overwrite still occupies a compiled slot.
		if (node.queue != queues[i] || node.schedule_position != slot || node.waits != plan.queueSteps()[slot].waits ||
			node.signal != plan.queueSteps()[slot].signal) return false;
#ifdef BOREAL_PROFILING
		if (node.recordings.size() != 1) return false;
		const auto& lane = node.recordings.front();
		if (lane.thread.empty() || lane.end < lane.begin) return false;
		const auto& sample = (*diagnostics.list_timings)[i];
		const bool supported = queues[i] != Queue::kCopy || copy_timestamps;
		if (sample.node != i || sample.queue != queues[i] || sample.name != diagnostics.nodes[i].name ||
			(sample.milliseconds >= 0) != supported) return false;
		if (supported)
		{
			const auto& zone = frame->tryRead()->gpu.at("Deferred renderer/" + sample.name);
			if (zone.gpu_frame != frame->getId() || zone.statistics.getLatest() != static_cast<float>(sample.milliseconds)) return false;
		}
#endif
	}
#ifdef BOREAL_PROFILING
	std::printf("PASS: graph timestamps Direct, Compute, Copy (%s)\n", copy_timestamps ? "supported" : "unavailable");
#endif
	std::array<uint32_t, 4> actual{};
	return skipped && cleared && readback->read(actual.data(), sizeof(actual)) && actual == std::array{ value, value, value, value };
}


bool checkGraphBarriers()
{
	using namespace render;
	RenderGraph graph;
	const auto data = graph.createBuffer("Shared UAV", { 16, 0, 4, EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
	for (int i = 0; i < 6; ++i)
	{
		if (!graph.addPass("Barrier", [&](RenderGraphBuilder& builder)
		{
			builder.setSideEffect();
			if (i == 4) builder.when([] { return false; });
			if (i < 2)
			{
				builder.singleDispatch();
				builder.write(data, EResourceState::kUnorderedAccess);
			}
			else builder.read(data, EResourceState::kShaderResource);
		}, [](RenderGraphContext&) {})) return false;
	}
	const auto plan = graph.compile();
	constexpr EGraphBarrier expected[] = { EGraphBarrier::kRequire, EGraphBarrier::kOrderUav,
		EGraphBarrier::kRequire, EGraphBarrier::kReuse, EGraphBarrier::kRequire, EGraphBarrier::kRequire };
	for (size_t i = 0; i < std::size(expected); ++i)
	{
		const auto batch = plan.bufferBarriers(i);
		if (batch.size() != 1 || batch.front().action != expected[i] || batch.front().order_at_exit) return false;
	}
	return plan.bufferBarriers(6).empty();
}


bool checkGraphBufferCommands(render::IRenderDevice& device)
{
	if (!checkGraphBarriers()) return false;
	using namespace render;
	TransientResourcePool pool(device);
	RenderGraph graph;
	const auto data = graph.createBuffer("Data", { 16, 0, 0, EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess });
	auto readback = device.getResourceManager().createUniqueBuffer({ 16, 0, 0, EBufferUsage::kCpuRead });
	if (!readback) return false;
	const auto result = graph.importBuffer("Readback", *readback);
	constexpr uint32_t value = 0x12345678;
	bool cleared = false;
	if (graph.addPass("Conflict", [data](RenderGraphBuilder& builder)
	{
		builder.write(data, EResourceState::kCopyDest);
		builder.write(data, EResourceState::kUnorderedAccess);
	}, [](RenderGraphContext&) {})) return false;
	if (!graph.addPass("Clear", [data](RenderGraphBuilder& builder)
	{
		builder.write(data, EResourceState::kUnorderedAccess);
	}, [&](RenderGraphContext& context)
	{
		cleared = !context.tryGetBuffer(result) && context.commands.clearBufferUavUint(context.getBuffer(data), value);
	})) return false;
	if (!graph.addPass("Copy", [data, result](RenderGraphBuilder& builder)
	{
		builder.read(data, EResourceState::kCopySrc);
		builder.write(result);
	}, [data, result](RenderGraphContext& context)
	{
		context.commands.copyBufferToReadback(context.getBuffer(data), context.getBuffer(result), 16);
	})) return false;
	if (!graph.execute(graph.compile(), pool)) return false;
	const FenceValue fence = device.executeDirectCommandLists();
	if (!fence) return false;
	pool.recordSubmission(fence);
	device.waitForDirectQueue(fence);
	Payload contents{};
	return cleared && readback->read(contents.data(), sizeof(contents)) && contents == Payload{ value, value, value, value };
}


bool checkTransientTextures(render::IRenderDevice& device)
{
	using namespace render;
	TransientResourcePool pool(device);
	ITexture::Desc desc{};
	desc.width = desc.height = 64;
	desc.format = ETextureFormat::kRGBA8_Unorm;
	desc.render_target = true;

	auto* first = pool.acquireTexture(desc);
	if (!first) return false;
	const auto id = first->getID();
	pool.recordSubmission(0);
	pool.trim();
	auto* second = pool.acquireTexture(desc);
	if (!second || second->getID() == id) return false;
	pool.discardRecording();

	// Reserve the next direct fence so the in-flight test is independent of GPU speed.
	const auto next = device.getResourceManager().deferredReleases().lastSubmission() + 1;
	auto* target = pool.acquireTexture(desc);
	if (!target || target->getID() != id) return false;
	ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Transient texture test");
	if (!commands) return false;
	commands->requireTextureState(*target, EResourceState::kRenderTarget);
	commands->setRenderTarget(*target);
	if (!device.submitCommandList(*commands)) return false;
	pool.recordSubmission(next);
	pool.trim();
	auto* concurrent = pool.acquireTexture(desc);
	const bool isolated = concurrent && concurrent->getID() != id;
	pool.discardRecording();
	const auto fence = device.executeDirectCommandLists();
	device.waitForDirectQueue(fence);
	if (!isolated || fence != next) return false;

	auto incompatible = desc;
	incompatible.unordered_access = true;
	auto* storage = pool.acquireTexture(incompatible);
	auto* reused = pool.acquireTexture(desc);
	if (!storage || storage->getDesc() != incompatible || !reused || reused->getID() != id) return false;
	pool.discardRecording();
	pool.trim();
	auto* fresh = pool.acquireTexture(desc);
	const bool trimmed = fresh && fresh->getID() != id;
	pool.discardRecording();
	return trimmed;
}


bool checkDeferredRelease(render::IRenderDevice& device)
{
	using namespace render;

	auto& manager = device.getResourceManager();
	auto& releases = manager.deferredReleases();
	const auto submit = [&]()
	{
		ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Deferred release test");
		if (!commands) return kInvalidFenceValue;
		if (!device.submitCommandList(*commands)) return kInvalidFenceValue;
		return device.executeDirectCommandLists();
	};

	const FenceValue start = submit();
	if (!start || start == kInvalidFenceValue || device.executeDirectCommandLists() || releases.lastSubmission() != start)
	{
		return false;
	}
	device.waitForDirectQueue(start);

	// Future fence values keep this deterministic even when the GPU finishes immediately.
	struct Probe
	{
		std::shared_ptr<int> lifetime = std::make_shared<int>(0);
	};
	auto retire = [&](FenceValue fence)
	{
		auto probe = std::make_unique<Probe>();
		std::weak_ptr<int> observer = probe->lifetime;
		releases.retire(std::move(probe), fence);
		return observer;
	};
	manager.resetGpuMemoryPeaks();
	const auto initial = manager.getGpuMemoryPeak();
	auto transient = manager.createUniqueBuffer({ 512 * 1024, 0, 0, EBufferUsage::kVertex }, EGpuMemoryGroup::kGeometry);
	if (!transient) return false;
	transient->setName("Peak only");
	const auto id = transient->getID();
	const auto peak_bytes = device.getGpuAllocatorStatistics().gpu.allocation_bytes;
	releases.retire(std::move(transient), start + 1);

	const auto second = retire(start + 2);
	const auto first = retire(start + 1);
	const auto same_batch = retire(start + 1);
	if (!retire(start).expired() || !retire(0).expired())
	{
		return false;
	}
	releases.collect();
	if (first.expired() || same_batch.expired() || second.expired() || submit() != start + 1)
	{
		return false;
	}
	device.waitForDirectQueue(start + 1);
	releases.collect();
	if (!first.expired() || !same_batch.expired() || second.expired() || submit() != start + 2)
	{
		return false;
	}
	device.waitForDirectQueue(start + 2);
	releases.collect();
	if (!second.expired()) return false;

	// The allocation lived entirely between samples. A smaller replacement must not appear in the peak.
	auto replacement = manager.createUniqueBuffer({ 64 * 1024, 0, 0, EBufferUsage::kVertex }, EGpuMemoryGroup::kFrame);
	if (!replacement) return false;
	const auto peak = manager.getGpuMemoryPeak();
	if (peak.bytes != peak_bytes || peak.entries.size() != initial.entries.size() + 1 || peak.last_submission != start) return false;
	uint64_t total = 0;
	bool found = false;
	for (const auto& entry : peak.entries)
	{
		total += entry.bytes;
		if (entry.id == replacement->getID()) return false;
		if (entry.id == id) found = entry.name == "Peak only" && entry.retirement_fence == start + 1;
	}
	if (!found || total != peak_bytes) return false;
	manager.resetGpuMemoryPeaks();
	const auto reset = manager.getGpuMemoryPeak();
	const size_t geometry = static_cast<size_t>(EGpuMemoryGroup::kGeometry);
	return reset.bytes == device.getGpuAllocatorStatistics().gpu.allocation_bytes && reset.bytes < peak_bytes &&
		reset.group_peaks[geometry] == initial.group_peaks[geometry] && peak.group_peaks[geometry] > reset.group_peaks[geometry];
}


bool checkCpuAssetCache(const render::IRenderDevice& device, render::FenceValue completed)
{
	render::ResourceCache cache;
	const render::VideoMemorySegment pressure{ 90ull << 20, 100ull << 20, true };
	std::shared_ptr<scene::ResourceManager> first = scene::ResourceManager::create();
	auto source = std::make_shared<asset::LoadedModelData>();
	source->primitives.emplace_back();
	const std::weak_ptr<const asset::LoadedModelData> observer = source;
	cache.addModel(first, "shared.glb", {}).model = std::move(source);
	first.reset();
	cache.retireScenes(completed);

	// Import runs on a worker. Keep the model available until the scene claims it on the render thread.
	auto snapshot = cache.snapshotCpuAssets();
	if (cache.trim(pressure, device))
	{
		return false;
	}
	std::shared_ptr<scene::ResourceManager> second = scene::ResourceManager::create();
	second->setCpuAssetCache(snapshot);
	const auto& reused = second->getOrLoadModel("second", "shared.glb");
	snapshot.reset();
	if (&reused != observer.lock().get() || cache.trim(pressure, device))
	{
		return false;
	}
	const auto pending = second->takePendingModelUploads([&](const std::string& path) { return cache.pinModel(second, path); });
	if (!pending.empty() || cache.getStats().model_hits != 1)
	{
		return false;
	}

	second.reset();
	cache.retireScenes(completed);
	auto cancelled = cache.snapshotCpuAssets();
	cancelled.reset();
	return cache.trim(pressure, device) && observer.expired() && cache.snapshotCpuAssets()->models.empty();
}


bool checkEviction(render::ResourceCache& cache, render::IRenderDevice& device, render::FenceValue fence, render::TextureHandle texture)
{
	using namespace render;

	constexpr uint64_t mib = 1024 * 1024;
	const VideoMemorySegment pressure{ 90 * mib, 100 * mib, true };
	std::shared_ptr<scene::ResourceManager> a = scene::ResourceManager::create();
	std::shared_ptr<scene::ResourceManager> b = scene::ResourceManager::create();
	const std::weak_ptr<ITexture> observer = texture;
	cache.addModel(a, "old", {}).textures.push_back({ texture, {} });
	cache.addModel(a, "shared", {}).textures.push_back({ std::move(texture), {} });
	if (!cache.pinModel(b, "shared"))
	{
		return false;
	}
	const auto before = cache.getStats();
	if (before.models != 2 || before.model_hits != 1 || before.model_loads != 2 || before.textures != 1 || before.texture_bytes != 20)
	{
		return false;
	}
	auto held = cache.findModel("old");
	a.reset();
	cache.retireScenes(fence);
	if (cache.trim(pressure, device))
	{
		return false;
	}
	held.reset();
	if (cache.trim({}, device) || cache.trim({ 89 * mib, pressure.budget, true }, device) ||
		cache.trim({ pressure.usage, 0, true }, device))
	{
		return false;
	}

	// Simulate the next submission before the direct queue has signalled it.
	b.reset();
	cache.retireScenes(fence + 1);
	if (!cache.trim(pressure, device) || cache.findModel("old") || !cache.findModel("shared") || observer.expired() ||
		cache.trim(pressure, device))
	{
		return false;
	}
	ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Model retirement");
	if (!commands) return false;
	if (!device.submitCommandList(*commands)) return false;
	const FenceValue next = device.executeDirectCommandLists();
	if (next <= fence)
	{
		return false;
	}
	device.waitForDirectQueue(next);
	if (!cache.trim(pressure, device) || cache.findModel("shared") || !observer.expired())
	{
		return false;
	}
	const auto after = cache.getStats();
	return after.models == 0 && after.evictions == 2 && after.textures == 0 && after.texture_bytes == 0;
}


bool checkResourceCache(render::IRenderDevice& device)
{
	using namespace render;

	ResourceCache cache;
	GpuResourceManager& manager = device.getResourceManager();
	ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Shared texture test");
	if (!commands) return false;
	asset::LoadedTextureData texture;
	texture.width = 2;
	texture.height = 2;
	asset::MaterialTextureMips first_mips;
	first_mips.pixels.resize(20, 42);
	asset::MaterialTextureMips second_mips = first_mips;
	TextureHandle first = cache.getOrCreateTexture(manager, texture, first_mips, true, *commands);
	TextureHandle second = cache.getOrCreateTexture(manager, texture, second_mips, true, *commands);
	TextureHandle linear = cache.getOrCreateTexture(manager, texture, second_mips, false, *commands);
	second_mips.pixels.back() = 43;
	TextureHandle changed = cache.getOrCreateTexture(manager, texture, second_mips, true, *commands);
	if (!device.submitCommandList(*commands)) return false;
	const FenceValue fence = device.executeDirectCommandLists();
	if (!fence)
	{
		return false;
	}
	device.waitForDirectQueue(fence);
	if (!first || !linear || !changed || first != second || first == linear || first == changed)
	{
		return false;
	}

	const auto stats = cache.getStats();
	if (stats.textures != 3 || stats.texture_bytes != 60 || stats.texture_hits != 1 || stats.texture_uploads != 3)
	{
		return false;
	}
	const std::weak_ptr<ITexture> observer = first;
	first.reset();
	if (observer.expired())
	{
		return false;
	}
	second.reset();
	linear.reset();
	return observer.expired() && checkEviction(cache, device, fence, std::move(changed)) && checkCpuAssetCache(device, fence);
}


int64_t barrierCounter(const std::vector<core::DebugStatSample>& stats, const char* name)
{
	for (const auto& stat : stats)
	{
		if (stat.group == "Render Device" && stat.name == name) return stat.value;
	}
	return -1;
}


bool checkTerrainBuffers(render::IRenderDevice& device, render::ITexture& white)
{
	using namespace render;
	auto& releases = device.getResourceManager().deferredReleases();
	const auto submit = [&]()
	{
		ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Terrain lifetime");
		if (!commands) return kInvalidFenceValue;
		if (!device.submitCommandList(*commands)) return kInvalidFenceValue;
		return device.executeDirectCommandLists();
	};

	const FenceValue start = submit();
	if (!start || start == UINT64_MAX) return false;
	device.waitForDirectQueue(start);
	releases.collect();
	const auto baseline = device.getGpuAllocatorStatistics().upload;
	const auto live = [&]() { return device.getGpuAllocatorStatistics().upload.allocation_count - baseline.allocation_count; };

	const auto terrain = std::make_shared<scene::Terrain>(scene::Terrain::ESize::k128Meters);
	const auto grass = std::make_shared<scene::FoliageLayer>();
	grass->model = std::make_shared<scene::StaticMeshActor>();
	grass->instances.push_back({ { 1.0f, 1.0f } });
	const scene::TerrainMaterial material{};
	{
		RenderMeshCache cache(device, white);
		const auto meshes = cache.prepareTerrain(terrain.get(), material, material, 0);
		if (meshes.meshes.size() != 64 || live() != 65) return false;
		if (cache.prepareFoliage(terrain, grass, 0).count != 1 || live() != 66) return false;
		if (cache.prepareTerrain(terrain.get(), material, material, start).changed || live() != 66) return false;

		// Hold both generations through a future fence, even on a fast GPU.
		const scene::Terrain smaller;
		if (cache.prepareTerrain(&smaller, material, material, start + 1).meshes.size() != 16) return false;
		cache.prepareFoliage(nullptr, nullptr, start + 1);
		cache.prepareTerrain(nullptr, material, material, start + 1);
		releases.collect();
		if (live() != 82 || submit() != start + 1) return false;
		device.waitForDirectQueue(start + 1);
		releases.collect();
		if (live() != 0) return false;

		// Destroy the cache while it still owns the current terrain and grass.
		if (cache.prepareTerrain(terrain.get(), material, material, 0).meshes.size() != 64) return false;
		if (cache.prepareFoliage(terrain, grass, 0).count != 1 || live() != 66) return false;
	}
	releases.collect();
	const auto after = device.getGpuAllocatorStatistics().upload;
	return after.allocation_count == baseline.allocation_count && after.allocation_bytes == baseline.allocation_bytes;
}


bool checkQueueFences(render::IRenderDevice& device)
{
	using namespace render;
	using Queue = ECommandListType;
	constexpr std::array queues{ Queue::kDirect, Queue::kCompute, Queue::kCopy };
	auto& resources = device.getResourceManager();
	auto& releases = resources.deferredReleases();
	for (const auto producer : queues)
	{
		const auto empty = device.executeCommandLists(producer);
		if (empty.queue != producer || !empty.empty() || !device.waitForFence(empty) || !device.isFenceComplete(empty)) return false;
		const auto signal = device.signalQueue(producer);
		if (!signal.valid() || signal.queue != producer) return false;
		for (const auto consumer : queues)
		{
			const auto before = releases.lastSubmission();
			const auto skipped = device.waitQueue(consumer, empty);
			if (!skipped.empty() || skipped.queue != consumer) return false;
			for (const auto value : { signal.value + 1, kInvalidFenceValue })
			{
				const QueueFence invalid{ producer, value };
				if (device.waitForFence(invalid) || device.isFenceComplete(invalid)) return false;
				if (device.waitQueue(consumer, invalid).value != kInvalidFenceValue) return false;
			}
			if (releases.lastSubmission() != before) return false;
			const auto joined = device.waitQueue(consumer, signal);
			if (!joined.valid() || joined.queue != consumer) return false;
			if (consumer == producer && joined.value != signal.value) return false;
			if (releases.lastSubmission() != (consumer == Queue::kDirect ? joined.value : before)) return false;
			if (!device.waitForFence(joined) || !device.isFenceComplete(signal) || !device.isFenceComplete(joined)) return false;
		}
	}

	// Wrap the submission FIFO several times without a CPU wait between packets.
	auto tail = device.signalQueue(Queue::kDirect);
	if (!tail.valid()) return false;
	for (size_t i = 0; i < 96; ++i)
	{
		const auto previous = tail;
		const auto consumer = queues[(i + 1) % queues.size()];
		tail = device.waitQueue(consumer, previous);
		if (!tail.valid() || tail.queue != consumer) return false;
	}
	if (!device.waitForFence(tail) || !device.isFenceComplete(tail)) return false;

	// Copy writes a default-heap buffer. Compute reads it into staging. The
	// only CPU wait is on Direct, after it joins the compute timeline.
	constexpr uint32_t expected = 0x1234abcd;
	auto buffer = resources.createUniqueBuffer({ sizeof(expected), 0, sizeof(expected), EBufferUsage::kStructured });
	auto result = resources.createUniqueBuffer({ sizeof(expected), 0, 0, EBufferUsage::kCpuRead });
	if (!buffer || !result) return false;
	const auto previous = releases.lastSubmission();
	ICommandList* copy = device.acquireCommandList(Queue::kCopy, "Queue fence upload");
	if (!copy) return false;
	if (!copy->uploadBuffer(*buffer, &expected, sizeof(expected))) return false;
	if (!device.submitCommandList(*copy)) return false;
	const auto uploaded = device.executeCommandLists(Queue::kCopy);
	if (!uploaded.valid() || !device.waitQueue(Queue::kCompute, uploaded).valid()) return false;
	ICommandList* compute = device.acquireCommandList(Queue::kCompute, "Queue fence readback");
	if (!compute) return false;
	compute->copyBufferToReadback(*buffer, *result, sizeof(expected));
	if (!device.submitCommandList(*compute)) return false;
	const auto copied = device.executeCommandLists(Queue::kCompute);
	if (!copied.valid() || releases.lastSubmission() != previous) return false;
	const auto done = device.waitQueue(Queue::kDirect, copied);
	if (!done.valid() || releases.lastSubmission() != done.value || !device.waitForFence(done)) return false;
	uint32_t actual = 0;
	return device.isFenceComplete(uploaded) && device.isFenceComplete(copied) && result->read(&actual, sizeof(actual)) && actual == expected;
}


bool checkMultiQueueStates(render::IRenderDevice& device)
{
	using namespace render;
	using Queue = ECommandListType;
	using State = EResourceState;
	auto& resources = device.getResourceManager();
	constexpr auto usage = EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess;
	auto buffer = resources.createUniqueBuffer({ 16, 0, 0, usage });
	auto result = resources.createUniqueBuffer({ 16, 0, 0, EBufferUsage::kCpuRead });
	ITexture::Desc desc{};
	desc.width = desc.height = 1;
	desc.format = ETextureFormat::kRGBA8_Unorm;
	desc.render_target = true;
	auto texture = resources.createUniqueTexture(desc);
	if (!texture || !buffer || !result) return false;
	auto pixels = device.createTextureReadback(*texture);
	if (!pixels) return false;

	// Queue the consumers first. Execution order alone must establish dependencies.
	ICommandList* copy = device.acquireCommandList(Queue::kCopy, "Tracked Copy readback");
	if (!copy) return false;
	copy->requireTextureState(*texture, State::kCopySrc);
	copy->requireBufferState(*buffer, State::kCopySrc);
	device.copyTextureToReadback(*copy, *texture, *pixels);
	copy->copyBufferToReadback(*buffer, *result, 16);
	if (!device.submitCommandList(*copy)) return false;

	ICommandList* compute = device.acquireCommandList(Queue::kCompute, "Tracked Compute clear");
	if (!compute) return false;
	compute->requireTextureState(*texture, State::kShaderResource);
	compute->requireBufferState(*buffer, State::kUnorderedAccess);
	constexpr uint32_t value = 0xcafebabe;
	if (!compute->clearBufferUavUint(*buffer, value)) return false;
	if (!device.submitCommandList(*compute)) return false;

	ICommandList* direct = device.acquireCommandList(Queue::kDirect, "Tracked Direct clear");
	if (!direct) return false;
	direct->requireTextureState(*texture, State::kRenderTarget);
	direct->clearRenderTarget(*texture, 0.0f, 0.0f, 0.0f, 0.0f);
	direct->requireBufferState(*buffer, State::kUnorderedAccess);
	if (!direct->clearBufferUavUint(*buffer, 0)) return false;
	if (!device.submitCommandList(*direct)) return false;
	const auto drawn = device.executeCommandLists(Queue::kDirect);

	// This pending list must survive both Direct handoff prologues.
	ICommandList* tail = device.acquireCommandList(Queue::kDirect, "Reacquire after Copy decay");
	if (!tail) return false;
	tail->requireTextureState(*texture, State::kShaderResource);
	tail->requireBufferState(*buffer, State::kShaderResource);
	if (!device.submitCommandList(*tail)) return false;
	const auto cleared = device.executeCommandLists(Queue::kCompute);
	const auto copied = device.executeCommandLists(Queue::kCopy);
	const auto done = device.executeCommandLists(Queue::kDirect);
	if (!drawn.valid() || !cleared.valid() || !copied.valid() || !done.valid() || !device.waitForFence(done)) return false;
	if (!device.isFenceComplete(cleared) || !device.isFenceComplete(copied)) return false;

	std::array<uint32_t, 4> data{};
	if (!result->read(data.data(), sizeof(data)) || data != std::array{ value, value, value, value }) return false;
	const auto mapping = pixels->map();
	if (!mapping.data) return false;
	const unsigned char expected[] = { 0, 0, 0, 0 };
	const bool matches = std::memcmp(mapping.data, expected, sizeof(expected)) == 0;
	pixels->unmap();
	if (!matches) return false;

	// A buffer-only dependency cannot piggyback on the texture handoff.
	constexpr std::array upload{ 7u, 11u, 13u, 17u };
	ICommandList* write = device.acquireCommandList(Queue::kCopy, "Buffer-only producer");
	if (!write) return false;
	if (!write->uploadBuffer(*buffer, upload.data(), sizeof(upload))) return false;
	if (!device.submitCommandList(*write)) return false;
	const auto written = device.executeCommandLists(Queue::kCopy);
	ICommandList* read = device.acquireCommandList(Queue::kCompute, "Buffer-only consumer");
	if (!read) return false;
	read->requireBufferState(*buffer, State::kCopySrc);
	read->copyBufferToReadback(*buffer, *result, sizeof(upload));
	if (!device.submitCommandList(*read)) return false;
	const auto consumed = device.executeCommandLists(Queue::kCompute);
	if (!written.valid() || !consumed.valid() || !device.waitForFence(consumed)) return false;
	return device.isFenceComplete(written) && result->read(data.data(), sizeof(data)) && data == upload;
}


bool checkCommandQueues(render::IRenderDevice& device)
{
	using namespace render;
	auto& resources = device.getResourceManager();
	const IBuffer::Desc desc{ sizeof(uint32_t), 0, 0, EBufferUsage::kCpuRead };
	std::array readbacks{ resources.createUniqueBuffer(desc), resources.createUniqueBuffer(desc) };
	if (!readbacks[0] || !readbacks[1]) return false;

	for (const auto type : { ECommandListType::kDirect, ECommandListType::kCompute, ECommandListType::kCopy })
	{
		FenceValue previous = 0;
		for (uint32_t round = 0; round < 3; ++round)
		{
			if (!device.executeCommandLists(type).empty()) return false;
			const uint32_t base = 100 * (1 + static_cast<uint32_t>(type)) + 10 * round;
			for (uint32_t index = 0; index < readbacks.size(); ++index)
			{
				ICommandList* list = device.acquireCommandList(type, "Queue batch smoke");
				if (!list) return false;
				const uint32_t value = base + index;
				const auto upload = list->allocateUpload(sizeof(value));
				if (!upload.isValid()) return false;
				std::memcpy(upload.data, &value, sizeof(value));
				list->copyBufferToReadback(*upload.buffer, *readbacks[index], sizeof(value), upload.offset);
				if (!device.submitCommandList(*list)) return false;
			}

			const QueueFence fence = device.executeCommandLists(type);
			if (fence.queue != type || !fence.valid() || fence.value <= previous) return false;
			previous = fence.value;
			if (!device.waitForFence(fence) || !device.isFenceComplete(fence)) return false;
			for (uint32_t index = 0; index < readbacks.size(); ++index)
			{
				uint32_t actual = 0;
				if (!readbacks[index]->read(&actual, sizeof(actual)) || actual != base + index) return false;
			}
		}
	}
	return true;
}


bool checkDescriptorTables(render::IRenderDevice& device)
{
	using namespace render;
	device.waitGpuIdle();
	const auto used = [&device]() { return device.getDescriptorStatistics().shader_visible_cbv_srv_uav.used; };
	const auto baseline = used();
	constexpr auto usage = EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess;
	auto buffer = device.getResourceManager().createUniqueBuffer({ 16, 0, 0, usage });
	if (!buffer) return false;

	for (uint32_t index = 0; index < 3; ++index)
	{
		ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Descriptor reuse");
		if (!commands) return false;
		if (used() != baseline) return false;
		commands->requireBufferState(*buffer, EResourceState::kUnorderedAccess);
		if (!commands->clearBufferUavUint(*buffer, 0)) return false;
		commands->bufferUavBarrier(*buffer);
		if (!commands->clearBufferUavUint(*buffer, index + 1) || used() != baseline + 1) return false;
		if (!device.submitCommandList(*commands)) return false;
		const auto fence = device.executeDirectCommandLists();
		if (!fence) return false;
		device.waitForDirectQueue(fence);
	}
	device.waitGpuIdle();
	return used() == baseline;
}


bool checkBufferTransitions(render::IRenderDevice& device)
{
	using namespace render;
	auto& resources = device.getResourceManager();
	constexpr auto usage = EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess;
	auto buffer = resources.createUniqueBuffer({ 16, 0, 0, usage });
	auto readback = resources.createUniqueBuffer({ 16, 0, 0, EBufferUsage::kCpuRead });
	ITexture::Desc desc{};
	desc.width = desc.height = 1;
	desc.format = ETextureFormat::kRGBA8_Unorm;
	desc.render_target = true;
	auto texture = resources.createUniqueTexture(desc);
	if (!buffer || !readback || !texture) return false;

	core::DebugStats::endFrame();
	ICommandList* reader = device.acquireCommandList(ECommandListType::kDirect, "Stale buffer reader");
	if (!reader) return false;
	reader->requireBufferState(*buffer, EResourceState::kCopySrc);
	reader->copyBufferToReadback(*buffer, *readback, 16);

	ICommandList* writer = device.acquireCommandList(ECommandListType::kDirect, "Mixed barriers");
	if (!writer) return false;
	writer->requireTextureState(*texture, EResourceState::kRenderTarget);
	writer->requireBufferState(*buffer, EResourceState::kUnorderedAccess);
	writer->requireBufferState(*buffer, EResourceState::kUnorderedAccess);
	constexpr uint32_t value = 0x12345678;
	if (!writer->clearBufferUavUint(*buffer, value)) return false;
	// clearBufferUavUint already orders the clear. The counters below require exactly one UAV barrier.
	writer->requireTextureState(*texture, EResourceState::kShaderResource);
	if (!device.submitCommandList(*writer)) return false;
	if (!device.submitCommandList(*reader)) return false;

	// Lists in the same execution share state, even if the last list emits no work.
	ICommandList* tail = device.acquireCommandList(ECommandListType::kDirect, "Pending buffer state");
	if (!tail) return false;
	tail->requireBufferState(*buffer, EResourceState::kCopySrc);
	if (!device.submitCommandList(*tail)) return false;
	const auto fence = device.executeDirectCommandLists();
	if (!fence) return false;
	device.waitForDirectQueue(fence);
	core::DebugStats::endFrame();
	const auto stats = core::DebugStats::getSnapshot();
	if (barrierCounter(stats, "Buffer transitions") != 3 || barrierCounter(stats, "Buffer transitions skipped") != 2 ||
		barrierCounter(stats, "Buffer state corrections") != 1 || barrierCounter(stats, "Texture transitions") != 3 ||
		barrierCounter(stats, "UAV barriers") != 1 || barrierCounter(stats, "Resource barrier batches") != 5) return false;

	std::array<uint32_t, 4> result{};
	const std::array expected{ value, value, value, value };
	if (!readback->read(result.data(), sizeof(result)) || result != expected) return false;

	// After execution the same buffer must start in COMMON.
	ICommandList* next = device.acquireCommandList(ECommandListType::kDirect, "Buffer decay");
	if (!next) return false;
	next->requireBufferState(*buffer, EResourceState::kCommon);
	next->requireBufferState(*buffer, EResourceState::kCopySrc);
	next->copyBufferToReadback(*buffer, *readback, 16);
	if (!device.submitCommandList(*next)) return false;
	const auto next_fence = device.executeDirectCommandLists();
	if (!next_fence) return false;
	device.waitForDirectQueue(next_fence);
	core::DebugStats::endFrame();
	const auto decay = core::DebugStats::getSnapshot();
	result.fill(0);
	return barrierCounter(decay, "Buffer transitions skipped") == 1 && barrierCounter(decay, "Buffer transitions") == 1 &&
		readback->read(result.data(), sizeof(result)) && result == expected;
}


bool checkTextureTransitions(render::IRenderDevice& device)
{
	using namespace render;

	// Cross the D3D12 stack batch boundary and check the final texture via readback.
	std::array<UniqueTexture, 17> owners{};
	std::array<ITexture*, 17> textures{};
	ITexture::Desc desc{};
	desc.width = 1;
	desc.height = 1;
	desc.format = ETextureFormat::kRGBA8_Unorm;
	desc.render_target = true;
	for (size_t i = 0; i < owners.size(); ++i)
	{
		owners[i] = device.getResourceManager().createUniqueTexture(desc);
		if (!owners[i]) return false;
		textures[i] = owners[i].get();
	}
	auto readback = device.createTextureReadback(*textures.back());
	if (!readback) return false;

	core::DebugStats::endFrame();
	// Record the reader before the writer. Its initial SRV assumption is stale at submission.
	ICommandList* reader = device.acquireCommandList(ECommandListType::kDirect, "Tracked texture readback");
	if (!reader) return false;
	reader->requireTextureStates({}, EResourceState::kCopySrc);
	reader->requireTextureStates(textures, EResourceState::kShaderResource);
	reader->requireTextureStates(textures, EResourceState::kCopySrc);
	reader->requireTextureState(*textures.back(), EResourceState::kCopySrc);
	device.copyTextureToReadback(*reader, *textures.back(), *readback);
	reader->transitionTextures(textures, EResourceState::kCopySrc, EResourceState::kShaderResource);

	ICommandList* writer = device.acquireCommandList(ECommandListType::kDirect, "Texture transition batches");
	if (!writer) return false;
	writer->transitionTextures({}, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	writer->transitionTextures(textures, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	writer->requireTextureStates(textures, EResourceState::kRenderTarget);
	for (auto* texture : textures)
	{
		writer->clearRenderTarget(*texture, 0.0f, 0.0f, 0.0f, 0.0f);
	}
	if (!device.submitCommandList(*writer)) return false;
	if (!device.submitCommandList(*reader)) return false;
	const FenceValue fence = device.executeDirectCommandLists();
	if (!fence) return false;
	device.waitForDirectQueue(fence);

	core::DebugStats::endFrame();
	const auto stats = core::DebugStats::getSnapshot();
	// Four batches of 16 + 1 transitions including first-use initialization, plus one submission prologue for all 17 textures.
	if (barrierCounter(stats, "Texture transitions") != 85 || barrierCounter(stats, "Resource barrier batches") != 9 ||
		barrierCounter(stats, "Texture transitions skipped") != 35 || barrierCounter(stats, "Texture state corrections") != 17)
	{
		std::fprintf(stderr, "Unexpected texture barrier counters.\n");
		return false;
	}

	const auto mapping = readback->map();
	if (!mapping.data) return false;
	const unsigned char expected[] = { 0, 0, 0, 0 };
	const bool matches = std::memcmp(mapping.data, expected, sizeof(expected)) == 0;
	readback->unmap();
	return matches;
}


bool checkOptionalTargets(render::GpuResourceManager& manager)
{
	using namespace render;

	UniqueTexture hits;
	UniqueTexture composite;
	const auto stage = [&](FrameTargetResize& targets, bool trace, bool resolve, uint32_t width)
	{
		targets.requireColorTarget(hits, trace, width, 32, ETextureFormat::kRGBA16_Float, "TestHits");
		targets.requireColorTarget(composite, resolve, width, 32, ETextureFormat::kRGBA16_Float, "TestComposite");
	};

	FrameTargetResize targets(manager);
	stage(targets, false, false, 64);
	if (!targets.apply() || hits || composite) return false;
	stage(targets, true, true, 64);
	if (!targets.apply() || !hits || !composite) return false;
	auto* original_hits = hits.get();
	auto* original_composite = composite.get();

	// Cancelling a batch must preserve both a pending removal and a pending resize.
	{
		FrameTargetResize cancelled(manager);
		stage(cancelled, false, true, 128);
	}
	if (hits.get() != original_hits || composite.get() != original_composite) return false;
	stage(targets, false, true, 64);
	if (!targets.apply() || hits || composite.get() != original_composite) return false;
	stage(targets, true, false, 128);
	if (!targets.apply() || !hits || hits->getWidth() != 128 || composite) return false;
	stage(targets, false, false, 128);
	return targets.apply() && !hits && !composite;
}


bool checkFrameResize(render::FrameResources& frame, render::GpuResourceManager& manager, render::TransientResourcePool& pool)
{
	using namespace render;

	FrameRecording recording(pool);
	FrameTargetResize initial(manager);
	frame.stageDefaults(initial);
	if (!frame.applyResize(initial))
	{
		return false;
	}

	const auto allocate = [&](uint32_t width, uint32_t height)
	{
		FrameGraph targets(frame, frame.white(), width, height);
		return targets.graph.addGroup("Attach", [&](RenderGraphBuilder& builder)
		{
			builder.write(targets.depth);
			for (auto color : targets.colors) builder.write(color);
			builder.write(targets.hdr);
			builder.setSideEffect();
		}, [] {}) && targets.graph.executeFrame(recording);
	};
	if (!allocate(64, 48)) return false;
	ITexture* white = &frame.white();
	ITexture* black = &frame.black();
	ITexture* cube = &frame.blackCube();
	ITexture* depth = &frame.depth();
	ITexture* color = &frame.getGBuffer().base_color;
	ITexture* lighting = &frame.lighting();
	// Abandon a staged resize as if a later pass could not allocate its targets.
	{
		FrameTargetResize abandoned(manager);
		frame.stageDefaults(abandoned);
	}
	if (&frame.depth() != depth || &frame.getGBuffer().base_color != color || &frame.lighting() != lighting)
	{
		return false;
	}

	pool.discardRecording();
	pool.trim();
	if (!allocate(128, 72)) return false;
	const auto gbuffer = frame.getGBuffer();
	for (ITexture* texture : { &gbuffer.depth, &gbuffer.base_color, &gbuffer.normal, &gbuffer.material, &gbuffer.motion,
		&gbuffer.geometric_normal, &gbuffer.emissive, &gbuffer.specular, &frame.lighting() })
	{
		if (texture->getWidth() != 128 || texture->getHeight() != 72)
		{
			return false;
		}
	}
	return &frame.white() == white && &frame.black() == black && &frame.blackCube() == cube && cube->getDesc().cube;
}


bool checkFrameResources(render::IRenderDevice& device)
{
	auto& manager = device.getResourceManager();
	device.waitGpuIdle();
	manager.deferredReleases().collect();
	const auto before = device.getGpuAllocatorStatistics().gpu;
	{
		render::FrameResources frame;
		render::TransientResourcePool pool(device);
		if (!checkFrameResize(frame, manager, pool)) return false;
		manager.deferredReleases().collect();
		// Nine size-dependent targets and three persistent defaults.
		if (device.getGpuAllocatorStatistics().gpu.allocation_count != before.allocation_count + 12) return false;
	}
	const auto after = device.getGpuAllocatorStatistics().gpu;
	return after.allocation_count == before.allocation_count && after.allocation_bytes == before.allocation_bytes;
}


bool checkUploadAllocator(render::IRenderDevice& device, render::IBuffer& destination)
{
	using namespace render;

	GpuResourceManager& resources = device.getResourceManager();
	std::array<UniqueBuffer, 2> readbacks{};
	for (auto& buffer : readbacks)
	{
		buffer = resources.createUniqueBuffer({ sizeof(Payload), 0, 0, EBufferUsage::kCpuRead });
		if (!buffer)
		{
			return false;
		}
	}

	const auto upload_count = device.getGpuAllocatorStatistics().upload.allocation_count;
	std::array<const IBuffer*, 2> upload_pages{};
	const auto record_upload = [&](size_t index)
	{
		ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Upload allocator smoke");
		if (!commands) return;
		const UploadAllocation first = commands->allocateUpload(sizeof(Payload));
		const UploadAllocation second = commands->allocateUpload(sizeof(Payload), 256);
		const UploadAllocation large = commands->allocateUpload(512 * 1024);
		// Model a burst of independent mesh uploads on a list that might never be acquired again.
		bool burst = true;
		for (int i = 0; i < 8; ++i)
		{
			burst &= commands->allocateUpload(192 * 1024).isValid();
		}
		if (burst && first.isValid() && second.isValid() && large.isValid() && first.offset == 0 && first.buffer == second.buffer &&
			second.offset == 256 && large.buffer != first.buffer && !commands->allocateUpload(0).isValid())
		{
			const Payload values{ static_cast<uint32_t>(index), 29, 31, 37 };
			std::memcpy(second.data, values.data(), sizeof(values));
			commands->copyBufferToReadback(*second.buffer, *readbacks[index], sizeof(values), second.offset);
			upload_pages[index] = first.buffer;
		}
		if (!device.submitCommandList(*commands)) upload_pages[index] = nullptr;
	};

	std::thread other_thread(record_upload, size_t{ 1 });
	record_upload(0);
	other_thread.join();
	if (!upload_pages[0] || !upload_pages[1]) return false;
	const FenceValue fence = device.executeDirectCommandLists();
	if (fence == 0)
	{
		return false;
	}
	device.waitForDirectQueue(fence);
	for (size_t i = 0; i < upload_pages.size(); ++i)
	{
		Payload actual{};
		if (!readbacks[i]->read(actual.data(), sizeof(actual)) || actual != Payload{ static_cast<uint32_t>(i), 29, 31, 37 })
		{
			return false;
		}
	}
	// Each completed list may keep its first page, even before the next recording begins.
	if (device.getGpuAllocatorStatistics().upload.allocation_count > upload_count + upload_pages.size()) return false;
	if (upload_pages[0] == upload_pages[1])
	{
		return false;
	}

	ICommandList* reused = device.acquireCommandList(ECommandListType::kDirect, "Upload allocator reuse");
	if (!reused) return false;
	const UploadAllocation recycled = reused->allocateUpload(sizeof(Payload));
	const Payload expected{ 41, 43, 47, 53 };
	const bool reused_page = recycled.isValid() && recycled.offset == 0 &&
		(recycled.buffer == upload_pages[0] || recycled.buffer == upload_pages[1]);
	const bool uploaded = reused_page && reused->uploadBuffer(destination, expected.data(), sizeof(expected));
	if (uploaded)
	{
		reused->requireBufferState(destination, EResourceState::kCopySrc);
		reused->copyBufferToReadback(destination, *readbacks[0], sizeof(expected));
	}
	if (!device.submitCommandList(*reused)) return false;
	const FenceValue reuse_fence = device.executeDirectCommandLists();
	if (!uploaded || reuse_fence == 0)
	{
		return false;
	}
	device.waitForDirectQueue(reuse_fence);
	Payload actual{};
	return readbacks[0]->read(actual.data(), sizeof(actual)) && actual == expected;
}

}  // namespace


#ifdef BOREAL_PROFILING
static int checkFrameDiagnostics()
{
	// Stop CPU capture for one iteration and finish the earlier GPU queries out of order.
	render::CommandRecording owner;
	render::CommandRecording nested;
	auto shader = std::make_shared<render::ShaderDiagnostics>();
	shader->bytecode_id = 42;
	{
		const render::CommandRecordingScope active(&owner);
		render::CommandRecordingScope::pushZone("Raster");
		render::CommandRecordingScope::bind({ shader, shader });
		{
			const render::CommandRecordingScope other(&nested);
			render::CommandRecordingScope::bind({ shader });
		}
		render::CommandRecordingScope::popZone();
		render::CommandRecordingScope::bind({ shader });
	}
	if (owner.shaders.size() != 2 || owner.shaders[0].zone != "Raster" || !owner.shaders[1].zone.empty() ||
		nested.shaders.size() != 1 || !nested.shaders[0].zone.empty()) return 109;

	auto jobs = core::JobManager::create(1);
	std::promise<void> start;
	auto gate = start.get_future();
	core::JobHandle worker;
	std::shared_ptr<core::GpuFrameDiagnostics> delayed;
	{
		const core::FrameDiagnostics frame;
		worker = jobs->schedule("Delayed recording", [&]
		{
			gate.wait();
			const core::GpuTimingFrameScope timing_scope;
			delayed = core::GpuTimingFrameScope::getCurrent();
			delayed->submitList();
			delayed->submitList();
		});
		if (!worker) return 101;
	}
	const bool restored = !core::FrameDiagnostics::current() && !core::GpuTimingFrameScope::getCurrent();
	{
		const core::FrameDiagnostics frame;
		core::CpuTimelineFrameScope timeline(true);
		const core::GpuTimingFrameScope timing_scope;
		const auto current = core::GpuTimingFrameScope::getCurrent();
		start.set_value();
		worker.wait();
		if (!restored) return 102;
		if (!delayed || delayed->tryRead() || current->getId() != delayed->getId() + 1) return 103;
		current->submitList();
		current->record("Test pass", 9.0, 3);
		current->completeList();
		delayed->record("Test pass", 3.0, 2);
		delayed->completeList();
		if (delayed->tryRead()) return 104;
		delayed->record("Test pass", 2.0, 1);
		delayed->completeList();
		if (!delayed->tryRead() || !current->tryRead()) return 105;
		const auto& sample = delayed->tryRead()->gpu.at("Test pass");
		if (sample.statistics.getLatest() != 5.f || sample.gpu_frame != delayed->getId() || sample.order != 1) return 106;
		if (current->tryRead()->gpu.at("Test pass").statistics.getLatest() != 9.f) return 107;
		timeline.complete();
	}
	jobs.reset();
	const auto captured = core::CpuTimeline::getLatestFrame();
	if (!captured || captured->number != delayed->getId() + 1) return 108;
	return 0;
}
#endif


int main(int argc, char** argv)
{
#ifdef BOREAL_PROFILING
	const bool enabled = core::Profiler::isLocalTimingEnabled();
	core::Profiler::setLocalTimingEnabled(true);
	if (const int error = checkFrameDiagnostics()) return error;
	core::Profiler::recordGpu("Repeated zone", 2.0, 1, 1);
	core::Profiler::recordGpu("Repeated zone", 3.0, 2, 1);
	const auto sample = core::Profiler::getSnapshot().gpu.at("Repeated zone");
	if (sample.statistics.getLatest() != 5.f || sample.statistics.getAverage() != 5.f || sample.statistics.getMaximum() != 5.f) return 51;
	core::Profiler::recordGpu("Repeated zone", 1.0, 3, 2);
	if (core::Profiler::getSnapshot().gpu.at("Repeated zone").statistics.getLatest() != 1.f) return 52;
	core::Profiler::setLocalTimingEnabled(enabled);
#endif
	auto check_device = [argc, argv]()
	{
		render::IRenderDevice::CreationDesc settings{};
		auto device = render::IRenderDevice::create<render::ERenderAPI::kD3D12>(settings);
		if (!device) return 1;
		if (!checkGpuAllocator(*device)) return 13;
		if (argc == 1 && !checkBudgetPressure(*device)) return 18;
		if (argc > 1 && !checkEnvironmentCache(*device, argv[1])) return 17;
		auto& manager = device->getResourceManager();

		const render::IBuffer::Desc buffer_desc{ sizeof(Payload), 0, sizeof(uint32_t), render::EBufferUsage::kStructured };
		auto first_buffer = manager.createUniqueBuffer(buffer_desc);
		render::ITexture::Desc texture_desc{};
		texture_desc.width = 1;
		texture_desc.height = 1;
		texture_desc.format = render::ETextureFormat::kRGBA8_Unorm;
		auto first_texture = manager.createUniqueTexture(texture_desc);
		if (!first_buffer || !first_texture) return 2;
		if (!checkGraphResources(*first_texture, *first_buffer)) return 41;
		if (!checkGraphPasses(*device, *first_buffer)) return 42;
		if (!checkGraphCulling(*first_texture)) return 43;
		if (!checkGraphGroups(*device, *first_texture)) return 47;
		if (!checkGraphAllocations(*device, *first_texture, *first_buffer)) return 44;
		const unsigned char pixel[] = {32, 64, 128, 255};
		first_texture->uploadPixels(pixel, sizeof(pixel));

		std::array<render::UniqueBuffer, 80> buffers;
		for (auto& buffer : buffers)
		{
			buffer = manager.createUniqueBuffer(buffer_desc);
			if (!buffer) return 3;
		}
		std::array<render::UniqueTexture, 20> textures;
		for (auto& texture : textures)
		{
			texture = manager.createUniqueTexture(texture_desc);
			if (!texture) return 4;
		}

		// Borrowed pointers must still refer to the original heap objects.
		if (first_buffer->getDesc().size != sizeof(Payload) || first_texture->getDesc().width != 1) return 5;
		if (!checkUploadAllocator(*device, *first_buffer)) return 6;
		if (!checkGraphPhysicalTextures(*device)) return 45;
		if (!checkGraphDirectReuse(*device)) return 48;
		if (!checkFrameRetry(*device)) return 50;
		if (!checkFrameProgram(*device)) return 49;
		if (!checkGraphBufferCommands(*device)) return 46;
		if (!checkFrameResources(*device)) return 7;
		if (!checkResourceCache(*device)) return 8;
		if (!checkDeferredRelease(*device)) return 9;
		if (!checkTransientTextures(*device)) return 40;
		if (!checkOptionalTargets(manager)) return 10;
		if (!checkTextureTransitions(*device)) return 11;
		if (!checkBufferTransitions(*device)) return 12;
		if (!checkDescriptorTables(*device)) return 14;
		if (!checkCommandQueues(*device)) return 15;
		if (!checkQueueFences(*device)) return 53;
		if (!checkMultiQueueStates(*device)) return 54;
		if (!checkMultiQueueGraph(*device)) return 55;
		if (!checkTerrainBuffers(*device, *first_texture)) return 16;
		// Leave manager-owned objects queued to exercise the device shutdown drain.
		const auto pending = manager.deferredReleases().lastSubmission() + 1;
		manager.deferredReleases().retire(std::move(first_texture), pending);
		manager.deferredReleases().retire(std::move(first_buffer), pending);
		return 0;
	};

	for (int iteration = 0; iteration < 3; ++iteration)
	{
		if (const int result = check_device()) return result;
		std::printf("PASS: resource lifetime and upload allocator checks; device teardown %d\n", iteration + 1);
	}
}
