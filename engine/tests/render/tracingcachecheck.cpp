#include "interface/d3d12/d3d12renderdevice.hpp"
#include "interface/pipelinestate.hpp"
#include "raytracing/raybatch.hpp"
#include "passes/lighting/diffuse/softwaregipass.hpp"
#include "raytracingchecks.hpp"

#include <engine/core/jobs/jobmanager.h>
#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/texturereadback.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>
#include <engine/render/interface/renderdevice.h>

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdio>
#include <set>
#include <stdexcept>
#include <string_view>
#include <vector>


namespace {

using namespace render;


void check(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}


void checkDependencies()
{
	struct Available final : IPipelineState
	{
		Available() : IPipelineState(EPipelineType::kCompute) {}
		void setGpuDebugName() override {}
	} pso;

	for (uint32_t mask = 0; mask < 64; ++mask)
	{
		auto pipeline = [&](uint32_t bit) -> IPipelineState* { return mask & bit ? &pso : nullptr; };
		const SkyCachePipelines sky{ pipeline(1), pipeline(2), pipeline(4), pipeline(8), pipeline(16) };
		check(sky.supports(true, true) == bool(mask & 1), "BRDF sky depends on another sky pipeline");
		check(sky.supports(false, true) == ((mask & 22) == 22), "Wrong terminal sky requirements");
		check(sky.supports(false, false) == ((mask & 14) == 14), "Wrong separate sky requirements");

		const HitCachePipelines hit{ pipeline(1), pipeline(2), pipeline(4), pipeline(8), pipeline(16), pipeline(32) };
		check(hit.supportsSharing(false, false) == bool(mask & 4), "Wrong primary requirements");
		check(hit.supportsSharing(false, true) == bool(mask & 8), "Wrong accumulated requirements");
		check(hit.supportsSharing(true, true) == ((mask & 18) == 18), "Wrong BRDF cache requirements");
		check(hit.supportsLocal(true, 1) == ((mask & 34) == 34), "Wrong local cache requirements");
		check(!hit.supportsLocal(true, 2) && !hit.supportsLocal(false, 1), "Invalid local path sharing");
	}

	TracingCacheLifetime lifetime;
	lifetime.touch();
	check(!lifetime.recordSubmission(0) && !lifetime.recordSubmission(11), "Lost pending cache use");
	for (uint32_t i = 0; i < 29; ++i) check(!lifetime.recordSubmission(12 + i), "Premature retirement");
	lifetime.touch();
	check(!lifetime.recordSubmission(41), "Reuse did not reset idle time");
	for (uint32_t i = 0; i < 29; ++i) check(!lifetime.recordSubmission(42 + i), "Premature retirement after reuse");
	check(lifetime.recordSubmission(71) == 41 && !lifetime.recordSubmission(72), "Wrong retirement fence");
}


void checkMemory(IRenderDevice& device)
{
	auto& resources = device.getResourceManager();
	auto& releases = resources.deferredReleases();
	SkyBounceCache sky;
	HitLightingCache hit;
	const auto check_size = [&](uint32_t expected)
	{
		uint64_t bytes = 0;
		for (const auto& entry : resources.getGpuMemoryBreakdown())
		{
			if (entry.name.starts_with("SkyBounceCache") || entry.name.starts_with("HitLightingCache")) bytes += entry.bytes;
		}
		std::printf("Cache buffers: %llu bytes (expected %u MiB)\n", bytes, expected);
		check(bytes == (uint64_t{expected} << 20), "Unexpected cache memory");
	};
	const auto submit = [&](FenceValue fence)
	{
		sky.recordSubmission(releases, fence);
		hit.recordSubmission(releases, fence);
	};
	const auto use = [&](bool brdf, bool reflections)
	{
		check(sky.prepare(resources, brdf), "Missing sky buffers");
		check(hit.prepare(device, reflections, brdf), "Missing hit buffers");
		check(hit.publishesEntries() == reflections, "Stale cross-path sharing");
		ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Check tracing caches");
		check(commands != nullptr, "Could not begin cache clear");
		check(commands->clearBufferUavUint(sky.owners(), 0) && hit.begin(*commands), "Cache clear failed");
		check(device.submitCommandList(*commands), "Could not submit cache clear");
		const QueueFence fence = device.executeCommandLists(ECommandListType::kDirect);
		check(fence.valid(), "Cache clear execution failed");
		submit(fence.value);
		check(device.waitForFence(fence), "Cache clear did not complete");
		releases.collect();
		return fence.value;
	};

	check_size(0);
	use(true, false);
	check_size(8);
	use(true, true);
	check_size(40);
	use(false, true);
	check_size(76);
	for (uint32_t i = 0; i < 29; ++i) use(true, true);
	check_size(76);
	use(true, true);
	check_size(40);
	for (uint32_t i = 0; i < 30; ++i) use(true, false);
	check_size(8);

	// Reserve the next direct fence so the owners must stay alive until collection.
	const auto pending = releases.lastSubmission() + 1;
	check(sky.prepare(resources, true) && hit.prepare(device, false, true), "Owner reuse failed");
	ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Retire tracing caches");
	check(commands != nullptr, "Could not begin cache retirement");
	check(commands->clearBufferUavUint(sky.owners(), 0) && hit.begin(*commands), "Owner clear failed");
	check(device.submitCommandList(*commands), "Could not submit cache retirement");
	submit(pending);
	for (uint32_t i = 0; i < 30; ++i) submit(pending + 1 + i);
	uint32_t retired = 0;
	for (const auto& entry : resources.getGpuMemoryBreakdown())
	{
		if (entry.retirement_fence == pending) ++retired;
	}
	const QueueFence fence = device.executeCommandLists(ECommandListType::kDirect);
	check(fence.valid() && device.waitForFence(fence), "Cache retirement did not complete");
	releases.collect();
	check(fence.value == pending && retired == 2, "Owners released before their direct fence");
	check_size(0);
	use(false, true);
	check_size(76);
}


void checkPrimaryBatches(IRenderDevice& device, scene::Scene& scene)
{
	RenderSettings settings{};
	settings.render_width = 512;
	settings.render_height = 288;
	auto& passes = settings.passes;
	passes.indirect_diffuse.software_gi = true;
	passes.indirect_diffuse.sky_visibility = true;
	passes.indirect_diffuse.resolution = ESoftwareGiPixelResolution::kFull;
	passes.indirect_diffuse.bounces = 3;
	passes.indirect_diffuse.brdf_bounces = true;
	passes.indirect_diffuse.rays_per_pixel = 16;
	passes.indirect_specular.software_specular = true;
	passes.indirect_specular.resolution = ESoftwareGiPixelResolution::kFull;
	passes.ray_tracing.pair_gi_specular_primary_rays = true;
	passes.indirect_specular.ssr = false;
	auto& resources = device.getResourceManager();
	auto renderer = IRenderer::create<EShadingTechnique::kDeferred>(device, settings);
	auto output = resources.createUniqueTexture({ settings.render_width, settings.render_height, 1, 1, kBackBufferFormat, true });
	check(renderer && output, "Test renderer creation failed");
	test::checkRequestedTracing(*renderer);
	if (const auto uploaded = renderer->prepareSceneResources(scene)) device.waitForDirectQueue(uploaded);

	constexpr uint32_t pixels = 512 * 288;
	constexpr uint32_t step = raySamplesPerBatch(pixels, 16);
	static_assert(step == 14 && raySamplesPerBatch(pixels, 2) == 2);
	static_assert(raySamplesPerBatch(1920 * 1080, 16) == 1 && raySamplesPerBatch(960 * 540, 16) == 4);
	static_assert(raySamplesPerBatch(0, 16) == 0);

	renderer->setRayTraceStatsEnabled(true);
	for (uint32_t i = 0; i < 3; ++i)
	{
		renderer->render(scene, scene.getCamera(), *output, ERenderOutput::kTexture);
		device.waitForDirectQueue(resources.deferredReleases().lastSubmission());
		resources.deferredReleases().collect();
		test::checkTracingQueues(*renderer);
	}
	const auto& recording = renderer->getPassMapFrameGraph().recording;
	const auto check_buffer = [&](const char* name, uint32_t count, uint32_t stride)
	{
		for (const auto& entry : recording.resources)
		{
			if (entry.name != name) continue;
			std::printf("%s: %zu bytes\n", name, entry.bytes);
			check(entry.bytes == size_t(count) * stride, "Unexpected batch capacity");
			return;
		}
		throw std::runtime_error(name);
	};
	check_buffer("PairedPrimaryRays", pixels * (step + 1), kRayStride);
	check_buffer("PairedPrimaryHits", pixels * (step + 1), kRayHitStride);
	check_buffer("PixelGiBounceRays0", pixels * step, kRayStride);
	check_buffer("PixelGiBounceRays1", pixels * step, kRayStride);
	check_buffer("PixelGiBounceHits0", pixels * step, kRayHitStride);
	for (const auto& entry : recording.resources)
		check(entry.name != "PixelGiBounceHits1", "Unexpected second bounce hit buffer");
	const auto stats = renderer->getRayTraceStats();
	check(stats.has_value(), "No tracing counters");
	const auto count = [&](ERayTraceStage stage) { return stats->stages[static_cast<size_t>(stage)].submitted; };
	check(count(ERayTraceStage::kDiffusePrimary) == pixels * 16, "Incomplete diffuse sample coverage");
	check(count(ERayTraceStage::kSpecularPrimary) == pixels, "Incorrect specular tail");
	check(count(ERayTraceStage::kGiPrimary) == 0, "Shared primary traced twice");
	check(renderer->getPassFrameStatus().ray_pairing.primary == ERayPairingState::kPaired, "Missing primary pairing");
}


void checkLightingSwitches(IRenderDevice& device, IRenderer& renderer, ITexture& output, RenderPassSettings& passes, const auto& render_frame)
{
	using Gi = EGlobalIlluminationMethod;
	using Spec = EReflectionMethod;
	auto& diffuse = passes.indirect_diffuse;
	auto& specular = passes.indirect_specular;
	auto& tracing = passes.ray_tracing;
	passes.postprocess.anti_aliasing.taa = false;
	passes.postprocess.exposure.automatic = false;
	auto readback = device.createTextureReadback(output);
	check(readback != nullptr, "Unable to read lighting output");
	const auto& desc = output.getDesc();
	check(desc.format == ETextureFormat::kRGBA8_Unorm, "Unexpected lighting check format");
	uint32_t frame = 0;
	const auto verify = [&](Gi gi, Spec spec, EDebugRenderView view = EDebugRenderView::kFinal)
	{
		renderer.setDebugView(view);
		render_frame();
		const auto& status = renderer.getPassFrameStatus();
		std::printf("Frame %u, GI %u, reflections %u\n", frame++, unsigned(status.gi_method), unsigned(status.reflection_method));
		check(status.gi_method == gi, "Unexpected GI method");
		check(status.reflection_method == spec, "Unexpected reflection method");
		const auto& graph = renderer.getPassMapFrameGraph().recording;
		check(graph.issues.empty(), "Lighting graph has resource issues");
		if (frame == 1 && device.getInfo().supports_wave_operations)
		{
			bool arguments = false;
			bool packed = false;
			for (const auto& entry : graph.resources)
			{
				arguments |= entry.name == "Batch arguments";
				packed |= entry.name == "Opaque Indirect Commands";
			}
			check(arguments, "GPU culling did not produce indexed draw arguments");
			check(packed == device.getInfo().supports_indirect_geometry_bindings, "Unexpected indirect geometry path");
			std::printf("Indirect geometry bindings: %s\n", packed ? "packed" : "explicit");
		}

		ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Lighting switch readback");
		check(commands != nullptr, "Could not begin the lighting switch readback");
		commands->requireTextureState(output, EResourceState::kCopySrc);
		device.copyTextureToReadback(*commands, output, *readback);
		check(device.submitCommandList(*commands), "Could not submit the lighting switch readback");
		const QueueFence fence = device.executeCommandLists(ECommandListType::kDirect);
		check(fence.valid() && device.waitForFence(fence), "Lighting switch readback did not complete");
		const auto map = readback->map();
		check(map.data != nullptr, "Lighting readback failed");
		size_t lit = 0;
		for (uint32_t y = 0; y < desc.height; ++y)
		{
			const auto* row = reinterpret_cast<const uint8_t*>(map.data + y * map.row_pitch);
			for (uint32_t x = 0; x < desc.width; ++x)
			{
				if (row[x * 4] || row[x * 4 + 1] || row[x * 4 + 2]) ++lit;
			}
		}
		readback->unmap();
		check(lit > 0, "Empty lighting output");
	};
	const auto pair = [&](Gi gi = Gi::kSoftwarePixels, Spec spec = Spec::kSoftware)
	{
		verify(gi, spec);
		verify(gi, spec);
	};

	specular.software_specular = true;
	specular.ssr_fallback = true;
	diffuse.enabled = diffuse.software_gi = diffuse.sky_bounce = diffuse.sky_visibility = true;
	diffuse.ssgi_fallback = false;
	tracing.hit_lighting_cache = tracing.sky_bounce_cache = true;
	verify(Gi::kSoftwarePixels, Spec::kSoftware);
	pair();
	tracing.hit_lighting_cache = tracing.sky_bounce_cache = false;
	pair();
	tracing.hit_lighting_cache = true;
	pair();
	tracing.sky_bounce_cache = true;
	pair();
	diffuse.bounces = 1;
	pair();
	diffuse.ssgi_fallback = true;
	pair(Gi::kSsgiWithSoftwareGi);
	diffuse.sky_bounce = false;
	pair();
	diffuse.sky_bounce = true;
	diffuse.bounces = 2;
	pair();
	diffuse.software_gi = false;
	pair(Gi::kSsgi);
	diffuse.enabled = false;
	pair(Gi::kNone);
	diffuse.enabled = diffuse.software_gi = true;
	pair();

	specular.ssr = true;
	pair(Gi::kSoftwarePixels, Spec::kHybrid);
	specular.ssr_fallback = false;
	pair(Gi::kSoftwarePixels, Spec::kSeparate);
	specular.software_specular = false;
	pair(Gi::kSoftwarePixels, Spec::kSsr);
	specular.ssr = false;
	pair(Gi::kSoftwarePixels, Spec::kNone);
	specular.software_specular = true;
	pair();
	verify(Gi::kSoftwarePixels, Spec::kNone, EDebugRenderView::kSoftwareGiRaw);
	verify(Gi::kSsgi, Spec::kNone, EDebugRenderView::kSsgiRaw);
	verify(Gi::kNone, Spec::kNone, EDebugRenderView::kDiffuseSkyRaw);
	pair();
}


void checkLateFallback(scene::Scene& scene, IRenderer& renderer, RenderPassSettings& passes, uint32_t pixels, const auto& render_frame)
{
	// A thin but non-degenerate mesh keeps the tracing scene valid. Only prepareDiffuse rejects its extent after graph declaration.
	scene::StaticMeshActor* sphere = nullptr;
	for (const auto& actor : scene.getStaticMeshActors())
	{
		const bool selected = actor->getName() == "sphere_mat_roughness_3";
		actor->setVisible(selected);
		if (selected) sphere = actor.get();
	}
	check(sphere != nullptr, "Missing roughness test sphere");
	const auto original = sphere->getTransform();
	auto flat = original;
	flat.rotation = {};
	flat.scale.z *= 0.0001f;

	auto& diffuse = passes.indirect_diffuse;
	diffuse.ssgi = diffuse.sky_visibility = false;
	diffuse.bounces = 3;
	diffuse.rays_per_pixel = 1;
	diffuse.resolution = ESoftwareGiPixelResolution::kFull;
	passes.indirect_specular.software_specular = true;
	passes.indirect_specular.resolution = ESoftwareGiPixelResolution::kFull;
	auto& tracing = passes.ray_tracing;
	tracing.hit_lighting_cache = tracing.sky_bounce_cache = false;
	tracing.compaction = ERayCompactionMode::kDisabled;
	tracing.pair_gi_specular_primary_rays = tracing.pair_gi_specular_shadows = false;
	renderer.setRayTraceStatsEnabled(true);
	uint64_t last_frame = 0;
	const auto verify = [&](bool thin, bool sky)
	{
		sphere->setTransform(thin ? flat : original);
		scene.setDiffuseIblIntensity(sky ? 1.0f : 0.0f);
		// Stats are read back on the next frame. Wait for the new configuration to replace the previous sample.
		for (int i = 0; i < 3; ++i) render_frame();
		const auto& status = renderer.getPassFrameStatus();
		using Gi = EGlobalIlluminationMethod;
		check(status.gi_method == (thin ? Gi::kNone : Gi::kSoftwarePixels), "Unexpected diffuse fallback");
		check(status.reflection_method == EReflectionMethod::kSoftware, "Standalone software reflections unavailable");
		check(renderer.getPassMapFrameGraph().recording.issues.empty(), "Fallback graph has resource issues");
		const auto stats = renderer.getRayTraceStats();
		check(stats && stats->frame > last_frame, "Missing current fallback counters");
		last_frame = stats->frame;
		const auto count = [&](ERayTraceStage stage) { return stats->stages[static_cast<size_t>(stage)].submitted; };
		const auto gi = count(ERayTraceStage::kGiBounce);
		const auto specular = count(ERayTraceStage::kSpecularBounce);
		std::printf("Thin %d, sky %d, GI bounce rays %u, specular bounce rays %u\n", thin, sky, gi, specular);
		// Full-resolution, unpaired traces submit one ray per pixel per segment, including the terminal sky any-hit.
		const auto segments = (thin ? 0u : diffuse.bounces - 1) + (sky ? 1u : 0u);
		check(count(ERayTraceStage::kSpecularPrimary) == pixels, "Unexpected primary reflection budget");
		check(gi == (thin ? 0u : pixels * segments), "Unexpected GI continuation budget");
		check(specular == pixels * segments, "Unexpected specular continuation budget");
	};
	verify(false, true);
	verify(true, true);
	verify(true, false);
	verify(false, false);
}


void checkPasses(IRenderDevice& device, const char* data, std::string_view mode)
{
	auto scene = scene::SceneLoader::loadFromFile("test_pbr_material", data);
	check(scene && scene->hasCamera(), "Test scene unavailable");
	scene->setEnvironmentPath((std::filesystem::path(data) / "hdri/kloppenheim_05_sky_only_4k.btex").string());
	scene->setDiffuseIblIntensity(1.0f);
	scene->setHasDirectionalLight(true);
	scene->getDirectionalLight().enabled = true;
	check(scene->insertLight(scene::PointLight{}, 0), "Cannot add shadow source");
	if (mode == "--batches") return checkPrimaryBatches(device, *scene);
	RenderSettings settings{};
	settings.render_width = 160;
	settings.render_height = 90;
	auto& passes = settings.passes;
	passes.indirect_diffuse.bounces = 2;
	passes.indirect_diffuse.brdf_bounces = true;
	passes.indirect_specular.software_specular = false;
	passes.indirect_specular.ssr = false;
	auto& resources = device.getResourceManager();
	auto renderer = IRenderer::create<EShadingTechnique::kDeferred>(device, settings);
	auto output = resources.createUniqueTexture({ settings.render_width, settings.render_height, 1, 1, kBackBufferFormat, true });
	check(renderer && output, "Test renderer creation failed");
	test::checkRequestedTracing(*renderer);
	if (const auto uploaded = renderer->prepareSceneResources(*scene)) device.waitForDirectQueue(uploaded);
	const auto render_frame = [&]()
	{
		renderer->setPassSettings(passes);
		renderer->render(*scene, scene->getCamera(), *output, ERenderOutput::kTexture);
		device.waitForDirectQueue(resources.deferredReleases().lastSubmission());
		resources.deferredReleases().collect();
		test::checkTracingQueues(*renderer);
	};
	if (mode == "--switches") return checkLightingSwitches(device, *renderer, *output, passes, render_frame);
	if (mode == "--late-fallback")
		return checkLateFallback(*scene, *renderer, passes, settings.render_width * settings.render_height, render_frame);
	const auto frame = [&](uint32_t expected)
	{
		render_frame();
		// Only the diffuse generator produces BRDF sample records, including with specular reuse enabled.
		uint32_t records = 0;
		for (const auto& entry : renderer->getPassMapFrameGraph().recording.resources)
		{
			if (entry.name == "BrdfCosineSamples") ++records;
		}
		const auto& diffuse = passes.indirect_diffuse;
		const bool cached_samples = diffuse.bounces > 1 && diffuse.usesBrdfBounces() && passes.ray_tracing.hit_lighting_cache;
		check(records == (cached_samples ? 1u : 0u), "Unexpected BRDF sample buffer count");
		uint64_t bytes = 0;
		for (const auto& entry : resources.getGpuMemoryBreakdown())
		{
			if (entry.name.starts_with("SkyBounceCache") || entry.name.starts_with("HitLightingCache")) bytes += entry.bytes;
		}
		std::printf("Scene cache buffers: %llu bytes (expected %u MiB)\n", bytes, expected);
		check(bytes == (uint64_t{expected} << 20), "Unexpected scene cache memory");
	};
	frame(8);
	passes.indirect_specular.software_specular = true;
	frame(40);
	passes.indirect_diffuse.brdf_bounces = false;
	frame(76);
	passes.indirect_diffuse.merge_sky_bounces = false;
	frame(76);
	passes.indirect_diffuse.bounces = 1;
	passes.indirect_diffuse.merge_sky_bounces = true;
	frame(76);
	passes.indirect_diffuse.bounces = 2;
	passes.indirect_diffuse.brdf_bounces = true;
	passes.ray_tracing.hit_lighting_cache = false;
	passes.ray_tracing.sky_bounce_cache = false;
	frame(76);

	using enum ERayPairingState;
	const auto check_pairing = [&](ERayPairingState primary, ERayPairingState sun, ERayPairingState point)
	{
		frame(76);
		const auto& last = renderer->getPassFrameStatus().ray_pairing;
		check(last.primary == primary, "Unexpected primary pairing");
		check(last.sun == sun, "Unexpected sun pairing");
		check(last.point == point, "Unexpected point pairing");
	};
	// Legacy shadow-only requests still pair primary rays. A cache guard is not a cache hit.
	passes.ray_tracing.pair_gi_specular_shadows = true;
	passes.ray_tracing.hit_lighting_cache = true;
	check_pairing(kPaired, kHitCache, kHitCache);
	passes.ray_tracing.hit_lighting_cache = false;
	check_pairing(kPaired, kSunCsm, kPaired);
	passes.ray_tracing.sun_csm = false;
	check_pairing(kPaired, kPaired, kPaired);
	passes.indirect_diffuse.sky_visibility = false;
	check_pairing(kPaired, kPaired, kPaired);
	passes.ray_tracing.pair_gi_specular_shadows = false;
	passes.ray_tracing.pair_gi_specular_primary_rays = true;
	check_pairing(kPaired, kOff, kOff);
	passes.ray_tracing.pair_gi_specular_primary_rays = false;
	check_pairing(kOff, kOff, kOff);

	const auto history = [&](size_t surfaces, size_t lights, size_t half_size = 0)
	{
		std::set<uint64_t> ids;
		size_t surface_count = 0;
		size_t light_count = 0;
		size_t half_count = 0;
		uint64_t bytes = 0;
		for (const auto& entry : resources.getGpuMemoryBreakdown())
		{
			if (entry.name.starts_with("PixelGiHistorySurface")) ++surface_count;
			else if (entry.name.starts_with("PixelGiHistoryLight")) ++light_count;
			else continue;
			if (entry.width == 80 && entry.height == 45) ++half_count;
			else check(entry.width == 160 && entry.height == 90, "Unexpected history dimensions");
			ids.insert(entry.id);
			bytes += entry.bytes;
		}
		std::printf("Local history: %zu surfaces, %zu light textures, %llu bytes\n", surface_count, light_count, bytes);
		check(surface_count == surfaces && light_count == lights && half_count == half_size, "Unexpected local history allocation");
		return ids;
	};

	if (mode == "--expect-fallback")
	{
		const auto initial = history(4, 4);
		passes.indirect_diffuse.rays_per_pixel = 4;
		passes.indirect_diffuse.denoiser = ESoftwareGiDenoiser::kRelax;
		render_frame();
		check(history(4, 4) == initial, "Fallback recreated history");
		passes.indirect_diffuse.resolution = ESoftwareGiPixelResolution::kHalf;
		render_frame();
		history(4, 4, 4);
		return;
	}

	// NRD owns its temporal history. The local resolve only needs the current surface per signal.
	const auto initial = history(2, 0);
	passes.indirect_diffuse.rays_per_pixel = 4;
	render_frame();
	check(history(2, 0) == initial, "Sample count recreated a surface");
	passes.indirect_diffuse.denoiser = ESoftwareGiDenoiser::kTemporalBilateral;
	render_frame();
	const auto bilateral = history(3, 2);
	passes.indirect_diffuse.rays_per_pixel = 1;
	render_frame();
	check(history(3, 2) == bilateral, "Sample count recreated bilateral history");
	passes.indirect_diffuse.denoiser = ESoftwareGiDenoiser::kRelax;
	for (uint32_t i = 0; i < 29; ++i) render_frame();
	history(3, 2);
	render_frame();
	history(2, 0);
	passes.indirect_diffuse.resolution = ESoftwareGiPixelResolution::kHalf;
	render_frame();
	history(2, 0, 1);
	passes.indirect_diffuse.denoiser = ESoftwareGiDenoiser::kTemporalBilateral;
	render_frame();
	history(3, 2, 4);
	passes.indirect_diffuse.enabled = false;
	passes.indirect_specular.software_specular = false;
	for (uint32_t i = 0; i < 30; ++i) render_frame();
	history(0, 0);
	passes.indirect_diffuse.enabled = true;
	render_frame();
	history(2, 2, 4);
}

}  // namespace


int main(int argc, char** argv) try
{
	checkDependencies();
	for (int i = 1; i < argc; ++i)
	{
		if (std::string_view(argv[i]) != "--cpu-only") continue;
		check(argc == 2, "--cpu-only cannot be combined with a scene or D3D12 checks");
		std::puts("Tracing cache dependencies and lifetime checks passed (CPU only).");
		return 0;
	}
	const bool cpu_validation = argc > 1 && std::string_view(argv[argc - 1]) == "--cpu-validation";
	if (cpu_validation) --argc;
	Microsoft::WRL::ComPtr<ID3D12Debug1> debug;
	const bool available = SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
	if (cpu_validation && available) debug->EnableDebugLayer();
	auto jobs = core::JobManager::create(3);
	render::IRenderDevice::CreationDesc desc{};
	desc.enable_debug_validation_layer = !cpu_validation;
	desc.pipeline_jobs = jobs.get();
	auto device = render::IRenderDevice::create<render::ERenderAPI::kD3D12>(desc);
	check(device != nullptr, "Device creation failed");
	Microsoft::WRL::ComPtr<ID3D12InfoQueue> info;
	static_cast<render::D3D12RenderDevice&>(*device).getD3D12Device()->QueryInterface(IID_PPV_ARGS(&info));
	check(!available || info, "D3D12 debug layer did not start");
	const bool gpu_validation = available && !cpu_validation;
	check(device->getInfo().supports_indirect_geometry_bindings == !gpu_validation, "Unexpected geometry binding capability");
	checkMemory(*device);
	const std::string_view mode = argc == 3 ? argv[2] : "";
	check(argc <= 2 || mode == "--expect-fallback" || mode == "--batches" || mode == "--switches" || mode == "--late-fallback",
		"Usage: tracingcachecheck --cpu-only | [data-root [--expect-fallback|--batches|--switches|--late-fallback]] [--cpu-validation]");
	if (argc >= 2) checkPasses(*device, argv[1], mode);
	if (info)
	{
		for (uint64_t i = 0; i < info->GetNumStoredMessages(); ++i)
		{
			SIZE_T size = 0;
			info->GetMessage(i, nullptr, &size);
			std::vector<char> data(size);
			auto* message = reinterpret_cast<D3D12_MESSAGE*>(data.data());
			check(SUCCEEDED(info->GetMessage(i, message, &size)), "Failed to read D3D12 validation message");
			check(message->Severity > D3D12_MESSAGE_SEVERITY_WARNING, message->pDescription);
		}
	}
	std::printf("PASS tracing caches with %s validation\n", gpu_validation ? "GPU" : (info ? "CPU" : "no"));
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
