#include "../../source/render/source/environmentlightingcache.hpp"
#include "../../source/render/source/frameresources.hpp"
#include "../../source/render/source/frametargetresize.hpp"
#include "../../source/render/source/resourcecache.hpp"
#include "../../source/render/source/rendermeshcache.hpp"

#include <engine/core/utility/debugstats.h>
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
#include <thread>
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
	ICommandList& commands = device.acquireCommandList(ECommandListType::kDirect, "Budget pressure test");
	device.submitCommandList(commands);
	const auto fence = device.executeCommandLists(ECommandListType::kDirect);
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


bool checkDeferredRelease(render::IRenderDevice& device)
{
	using namespace render;

	auto& manager = device.getResourceManager();
	auto& releases = manager.deferredReleases();
	const auto submit = [&]()
	{
		ICommandList& commands = device.acquireCommandList(ECommandListType::kDirect, "Deferred release test");
		device.submitCommandList(commands);
		return device.executeCommandLists(ECommandListType::kDirect);
	};

	const FenceValue start = submit();
	if (!start || device.executeCommandLists(ECommandListType::kDirect) || releases.lastSubmission() != start)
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
	ICommandList& commands = device.acquireCommandList(ECommandListType::kDirect, "Model retirement");
	device.submitCommandList(commands);
	const FenceValue next = device.executeCommandLists(ECommandListType::kDirect);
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
	ICommandList& commands = device.acquireCommandList(ECommandListType::kDirect, "Shared texture test");
	asset::LoadedTextureData texture;
	texture.width = 2;
	texture.height = 2;
	asset::MaterialTextureMips first_mips;
	first_mips.pixels.resize(20, 42);
	asset::MaterialTextureMips second_mips = first_mips;
	TextureHandle first = cache.getOrCreateTexture(manager, texture, first_mips, true, commands);
	TextureHandle second = cache.getOrCreateTexture(manager, texture, second_mips, true, commands);
	TextureHandle linear = cache.getOrCreateTexture(manager, texture, second_mips, false, commands);
	second_mips.pixels.back() = 43;
	TextureHandle changed = cache.getOrCreateTexture(manager, texture, second_mips, true, commands);
	device.submitCommandList(commands);
	const FenceValue fence = device.executeCommandLists(ECommandListType::kDirect);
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
		if (stat.group == "RHI" && stat.name == name) return stat.value;
	}
	return -1;
}


bool checkTerrainBuffers(render::IRenderDevice& device, render::ITexture& white)
{
	using namespace render;
	auto& releases = device.getResourceManager().deferredReleases();
	const auto submit = [&]()
	{
		auto& commands = device.acquireCommandList(ECommandListType::kDirect, "Terrain lifetime");
		device.submitCommandList(commands);
		return device.executeCommandLists(ECommandListType::kDirect);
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
			if (device.executeCommandLists(type) != 0) return false;
			const uint32_t base = 100 * (1 + static_cast<uint32_t>(type)) + 10 * round;
			for (uint32_t index = 0; index < readbacks.size(); ++index)
			{
				auto& list = device.acquireCommandList(type, "Queue batch smoke");
				const uint32_t value = base + index;
				const auto upload = list.allocateUpload(sizeof(value));
				if (!upload.isValid()) return false;
				std::memcpy(upload.data, &value, sizeof(value));
				list.copyBufferToReadback(*upload.buffer, *readbacks[index], sizeof(value), upload.offset);
				device.submitCommandList(list);
			}

			const FenceValue fence = device.executeCommandLists(type);
			if (fence <= previous || fence == UINT64_MAX) return false;
			previous = fence;
			if (type == ECommandListType::kDirect)
			{
				device.waitForDirectQueue(fence);
				if (!device.isDirectQueueComplete(fence)) return false;
			}
			else
			{
				device.waitGpuIdle();
			}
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
		auto& commands = device.acquireCommandList(ECommandListType::kDirect, "Descriptor reuse");
		if (used() != baseline) return false;
		commands.requireBufferState(*buffer, EResourceState::kUnorderedAccess);
		if (!commands.clearBufferUavUint(*buffer, 0)) return false;
		commands.bufferUavBarrier(*buffer);
		if (!commands.clearBufferUavUint(*buffer, index + 1) || used() != baseline + 1) return false;
		device.submitCommandList(commands);
		const auto fence = device.executeCommandLists(ECommandListType::kDirect);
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
	auto& reader = device.acquireCommandList(ECommandListType::kDirect, "Stale buffer reader");
	reader.requireBufferState(*buffer, EResourceState::kCopySrc);
	reader.copyBufferToReadback(*buffer, *readback, 16);

	auto& writer = device.acquireCommandList(ECommandListType::kDirect, "Mixed barriers");
	writer.requireTextureState(*texture, EResourceState::kRenderTarget);
	writer.requireBufferState(*buffer, EResourceState::kUnorderedAccess);
	writer.requireBufferState(*buffer, EResourceState::kUnorderedAccess);
	constexpr uint32_t value = 0x12345678;
	if (!writer.clearBufferUavUint(*buffer, value)) return false;
	writer.bufferUavBarrier(*buffer);
	writer.requireTextureState(*texture, EResourceState::kShaderResource);
	device.submitCommandList(writer);
	device.submitCommandList(reader);

	// Lists in the same execution share state, even if the last list emits no work.
	auto& tail = device.acquireCommandList(ECommandListType::kDirect, "Pending buffer state");
	tail.requireBufferState(*buffer, EResourceState::kCopySrc);
	device.submitCommandList(tail);
	const auto fence = device.executeCommandLists(ECommandListType::kDirect);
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
	auto& next = device.acquireCommandList(ECommandListType::kDirect, "Buffer decay");
	next.requireBufferState(*buffer, EResourceState::kCommon);
	next.requireBufferState(*buffer, EResourceState::kCopySrc);
	next.copyBufferToReadback(*buffer, *readback, 16);
	device.submitCommandList(next);
	const auto next_fence = device.executeCommandLists(ECommandListType::kDirect);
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
	ICommandList& reader = device.acquireCommandList(ECommandListType::kDirect, "Tracked texture readback");
	reader.requireTextureStates({}, EResourceState::kCopySrc);
	reader.requireTextureStates(textures, EResourceState::kShaderResource);
	reader.requireTextureStates(textures, EResourceState::kCopySrc);
	reader.requireTextureState(*textures.back(), EResourceState::kCopySrc);
	device.copyTextureToReadback(reader, *textures.back(), *readback);
	reader.transitionTextures(textures, EResourceState::kCopySrc, EResourceState::kShaderResource);

	ICommandList& writer = device.acquireCommandList(ECommandListType::kDirect, "Texture transition batches");
	writer.transitionTextures({}, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	writer.transitionTextures(textures, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	writer.requireTextureStates(textures, EResourceState::kRenderTarget);
	for (auto* texture : textures)
	{
		writer.clearRenderTarget(*texture, 0.0f, 0.0f, 0.0f, 0.0f);
	}
	device.submitCommandList(writer);
	device.submitCommandList(reader);
	const FenceValue fence = device.executeCommandLists(ECommandListType::kDirect);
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


bool checkFrameResize(render::FrameResources& frame, render::GpuResourceManager& manager)
{
	using namespace render;

	FrameTargetResize initial(manager);
	frame.stageResize(64, 48, initial);
	if (!frame.applyResize(initial))
	{
		return false;
	}

	ITexture* white = &frame.white();
	ITexture* black = &frame.black();
	ITexture* cube = &frame.blackCube();
	ITexture* depth = &frame.depth();
	ITexture* color = &frame.getGBuffer().base_color;
	ITexture* lighting = &frame.lighting();
	// Abandon a staged resize as if a later pass could not allocate its targets.
	{
		FrameTargetResize abandoned(manager);
		frame.stageResize(96, 64, abandoned);
	}
	if (&frame.depth() != depth || &frame.getGBuffer().base_color != color || &frame.lighting() != lighting)
	{
		return false;
	}

	FrameTargetResize replacement(manager);
	frame.stageResize(128, 72, replacement);
	if (!frame.applyResize(replacement))
	{
		return false;
	}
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
		if (!checkFrameResize(frame, manager)) return false;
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

	std::array<const IBuffer*, 2> upload_pages{};
	const auto record_upload = [&](size_t index)
	{
		ICommandList& commands = device.acquireCommandList(ECommandListType::kDirect, "Upload allocator smoke");
		const UploadAllocation first = commands.allocateUpload(sizeof(Payload));
		const UploadAllocation second = commands.allocateUpload(sizeof(Payload), 256);
		const UploadAllocation large = commands.allocateUpload(512 * 1024);
		if (first.isValid() && second.isValid() && large.isValid() && first.offset == 0 && first.buffer == second.buffer &&
			second.offset == 256 && large.buffer != first.buffer && !commands.allocateUpload(0).isValid())
		{
			const Payload values{ static_cast<uint32_t>(index), 29, 31, 37 };
			std::memcpy(second.data, values.data(), sizeof(values));
			commands.copyBufferToReadback(*second.buffer, *readbacks[index], sizeof(values), second.offset);
			upload_pages[index] = first.buffer;
		}
		device.submitCommandList(commands);
	};

	std::thread other_thread(record_upload, size_t{ 1 });
	record_upload(0);
	other_thread.join();
	const FenceValue fence = device.executeCommandLists(ECommandListType::kDirect);
	if (fence == 0)
	{
		return false;
	}
	device.waitForDirectQueue(fence);
	for (size_t i = 0; i < upload_pages.size(); ++i)
	{
		Payload actual{};
		if (!upload_pages[i] || !readbacks[i]->read(actual.data(), sizeof(actual)) || actual != Payload{ static_cast<uint32_t>(i), 29, 31, 37 })
		{
			return false;
		}
	}
	if (upload_pages[0] == upload_pages[1])
	{
		return false;
	}

	ICommandList& reused = device.acquireCommandList(ECommandListType::kDirect, "Upload allocator reuse");
	const UploadAllocation recycled = reused.allocateUpload(sizeof(Payload));
	const Payload expected{ 41, 43, 47, 53 };
	const bool reused_page = recycled.isValid() && recycled.offset == 0 &&
		(recycled.buffer == upload_pages[0] || recycled.buffer == upload_pages[1]);
	const bool uploaded = reused_page && reused.uploadBuffer(destination, expected.data(), sizeof(expected));
	if (uploaded)
	{
		reused.requireBufferState(destination, EResourceState::kCopySrc);
		reused.copyBufferToReadback(destination, *readbacks[0], sizeof(expected));
	}
	device.submitCommandList(reused);
	const FenceValue reuse_fence = device.executeCommandLists(ECommandListType::kDirect);
	if (!uploaded || reuse_fence == 0)
	{
		return false;
	}
	device.waitForDirectQueue(reuse_fence);
	Payload actual{};
	return readbacks[0]->read(actual.data(), sizeof(actual)) && actual == expected;
}

}  // namespace


int main(int argc, char** argv)
{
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
		if (!checkFrameResources(*device)) return 7;
		if (!checkResourceCache(*device)) return 8;
		if (!checkDeferredRelease(*device)) return 9;
		if (!checkOptionalTargets(manager)) return 10;
		if (!checkTextureTransitions(*device)) return 11;
		if (!checkBufferTransitions(*device)) return 12;
		if (!checkDescriptorTables(*device)) return 14;
		if (!checkCommandQueues(*device)) return 15;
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
