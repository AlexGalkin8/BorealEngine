#include "../../source/render/source/frameresources.hpp"
#include "../../source/render/source/frametargetresize.hpp"
#include "../../source/render/source/resourcecache.hpp"

#include <engine/core/utility/debugstats.h>
#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/interface/texturereadback.h>
#include <engine/render/interface/gpuresourcemanager.h>

#include <engine/scene/resourcemanager.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace {

using Payload = std::array<uint32_t, 4>;


bool checkGpuAllocator(render::IRenderDevice& device)
{
	using namespace render;
	const auto before = device.getGpuAllocatorStatistics();
	{
		auto& resources = device.getResourceManager();
		constexpr size_t size = 256 * 1024;
		auto gpu = resources.createUniqueBuffer({ size, 0, 0, EBufferUsage::kVertex });
		auto upload = resources.createUniqueBuffer({ size, 0, 0, EBufferUsage::kCopyUpload });
		auto readback = resources.createUniqueBuffer({ size, 0, 0, EBufferUsage::kCpuRead });
		ITexture::Desc desc{};
		desc.width = desc.height = 128;
		desc.format = ETextureFormat::kRGBA8_Unorm;
		desc.render_target = true;
		auto texture = resources.createUniqueTexture(desc);
		if (!gpu || !upload || !readback || !texture) return false;

		const auto live = device.getGpuAllocatorStatistics();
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
	return second.expired();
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


bool checkFrameResources(render::GpuResourceManager& manager)
{
	using namespace render;

	FrameResources frame(manager);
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


bool checkUploadAllocator(render::IRenderDevice& device, render::IBuffer& destination)
{
	using namespace render;

	GpuResourceManager& resources = device.getResourceManager();
	std::array<IBuffer*, 2> readbacks{};
	for (IBuffer*& buffer : readbacks)
	{
		buffer = resources.createBuffer({ sizeof(Payload), 0, 0, EBufferUsage::kCpuRead });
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


int main()
{
	for (int iteration = 0; iteration < 3; ++iteration)
	{
		render::IRenderDevice::CreationDesc settings{};
		auto device = render::IRenderDevice::create<render::ERenderAPI::kD3D12>(settings);
		if (!device) return 1;
		if (!checkGpuAllocator(*device)) return 13;
		auto& manager = device->getResourceManager();

		const render::IBuffer::Desc buffer_desc{ sizeof(Payload), 0, sizeof(uint32_t), render::EBufferUsage::kStructured };
		auto* first_buffer = manager.createBuffer(buffer_desc);
		render::ITexture::Desc texture_desc{};
		texture_desc.width = 1;
		texture_desc.height = 1;
		texture_desc.format = render::ETextureFormat::kRGBA8_Unorm;
		auto* first_texture = manager.createTexture(texture_desc);
		if (!first_buffer || !first_texture) return 2;
		const unsigned char pixel[] = {32, 64, 128, 255};
		first_texture->uploadPixels(pixel, sizeof(pixel));

		for (int i = 0; i < 80; ++i)
		{
			if (!manager.createBuffer(buffer_desc)) return 3;
		}
		for (int i = 0; i < 20; ++i)
		{
			if (!manager.createTexture(texture_desc)) return 4;
		}

		// Borrowed pointers must still refer to the original heap objects.
		if (first_buffer->getDesc().size != sizeof(Payload) || first_texture->getDesc().width != 1) return 5;
		if (!checkUploadAllocator(*device, *first_buffer)) return 6;
		if (!checkFrameResources(manager)) return 7;
		if (!checkResourceCache(*device)) return 8;
		if (!checkDeferredRelease(*device)) return 9;
		if (!checkOptionalTargets(manager)) return 10;
		if (!checkTextureTransitions(*device)) return 11;
		if (!checkBufferTransitions(*device)) return 12;
		// Leave manager-owned objects queued to exercise the device shutdown drain.
		const auto pending = manager.deferredReleases().lastSubmission() + 1;
		manager.retireTexture(*first_texture, pending);
		manager.retireBuffer(*first_buffer, pending);
		device.reset();
		std::printf("PASS: resource lifetime and upload allocator checks; device teardown %d\n", iteration + 1);
	}
}
