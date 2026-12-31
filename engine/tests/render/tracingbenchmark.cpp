#include "raytracingchecks.hpp"
#include "tracingroute.hpp"

#include <engine/core/jobs/jobmanager.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/debug/raytracezones.h>
#include <engine/render/interface/gpuresourcemanager.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/interface/texture.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <process.h>
#include <stdexcept>
#include <string>
#include <string_view>


namespace {

using namespace render;
using namespace render::test::tracing;


scene::Camera cameraFor(scene::Camera camera, const View& view, int tick)
{
	const auto vector = [](const std::array<float, 3>& v) { return math::Vector3{ v[0], v[1], v[2] }; };
	const auto eye = vector(view.eye);
	camera.setLookAt(eye, eye + vector(view.direction), vector(view.up));
	camera.setPerspective(1.0212266f, 1920.f / 1080, 0.1f, 10000.f);
	const float phase = float(std::clamp(tick - kWarmup, 0, kMotion)) / kMotion;
	const float angle = 6.28318530718f * phase;
	const float lateral = std::sin(angle);
	const float forward = 0.5f - 0.5f * std::cos(angle);
	camera.move(0.72f * forward, 0.36f * lateral, 0.025f * std::sin(2 * angle));
	const auto pos = camera.getPosition();
	const auto dir = camera.getTarget() - pos;
	const float c = std::cos(0.24f * lateral);
	const float s = std::sin(0.24f * lateral);
	camera.setLookAt(pos, pos + math::Vector3{ dir.x * c + dir.z * s, dir.y + 0.04f * forward, dir.z * c - dir.x * s }, camera.getUp());
	camera.setAspect(1920.f / 1080);
	return camera;
}


RenderSettings benchmarkSettings()
{
	RenderSettings settings{};
	settings.render_width = 1920;
	settings.render_height = 1080;
	auto& diffuse = settings.passes.indirect_diffuse;
	diffuse.software_gi = true;
	diffuse.ssgi_fallback = false;
	diffuse.resolution = ESoftwareGiPixelResolution::kFull;
	diffuse.rays_per_pixel = 1;
	diffuse.bounces = 2;
	diffuse.brdf_bounces = true;
	diffuse.denoiser = ESoftwareGiDenoiser::kReblur;
	diffuse.sky_bounce = true;
	diffuse.merge_sky_bounces = true;
	diffuse.sky_visibility = true;
	diffuse.sky_nrd_relax = true;
	auto& specular = settings.passes.indirect_specular;
	specular.software_specular = true;
	specular.resolution = ESoftwareGiPixelResolution::kFull;
	specular.ssr = false;
	specular.ssr_fallback = false;
	auto& tracing = settings.passes.ray_tracing;
	tracing.hit_lighting_cache = true;
	tracing.sun_csm = true;
	tracing.sky_bounce_cache = true;
	tracing.compaction = ERayCompactionMode::kAnyHit;
	tracing.geometry_lod = ERayTracingGeometryLod::kHigh;
	tracing.bvh_mode = ERayTracingBvhMode::kSpatialSharedWide;
	auto& post = settings.passes.postprocess;
	post.anti_aliasing.taa = true;
	post.anti_aliasing.fxaa = false;
	post.exposure.automatic = false;
	post.exposure.ev = 0;
	return settings;
}


struct PendingFrame
{
	int tick;
	FenceValue fence;
	std::shared_ptr<const core::GpuFrameDiagnostics> gpu;
	std::shared_ptr<const GraphRecording::ListTimings> lists;
};


void collect(IRenderDevice& device, std::deque<PendingFrame>& pending, const char* view, std::ostream& out)
{
	const auto& frame = pending.front();
	if (!device.waitForDirectQueue(frame.fence)) throw std::runtime_error("Fence failed");
	device.collectGpuTimings();
	const auto* snapshot = frame.gpu->tryRead();
	if (!snapshot || frame.lists->empty()) throw std::runtime_error("Missing GPU diagnostics");

	const auto row = [&](const char* type, const std::string& name, double ms, double start)
	{
		out << view << '\t' << frame.tick << '\t' << frame.gpu->getId() << '\t' << type << '\t' << name << '\t' << ms << '\t' << start << '\n';
	};
	for (const auto& list : *frame.lists)
	{
		if (list.queue != ECommandListType::kDirect || !list.calibrated || list.milliseconds < 0 ||
			!std::isfinite(list.milliseconds) || !std::isfinite(list.begin_ms))
			throw std::runtime_error("Expected a calibrated Direct graph with complete timestamps");
		row("list", list.name, list.milliseconds, list.begin_ms);
	}
	for (const auto& [name, zone] : snapshot->gpu) row("zone", name, zone.statistics.getLatest(), 0);
	pending.pop_front();
}


void report(IRenderDevice& device, IRenderer& renderer, const char* view, int tick)
{
	const auto bvh = renderer.getBvhStats();
	if (!bvh || !bvh->triangles || bvh->geometry_lod != 0) throw std::runtime_error("Missing LOD0 BVH");
	const auto memory = device.getGpuAllocatorStatistics().gpu;
	const auto local = device.getVideoMemoryStatistics().local;
	constexpr double mib = 1024.0 * 1024.0;
	std::printf("%s %d triangles %u BVH %.3f update %.3f build %.3f GPU %.3f blocks %.3f local %.3f MiB\n",
		view, tick, bvh->triangles, bvh->getTotalMemory().allocated_bytes / mib, bvh->update_scratch.allocated_bytes / mib,
		bvh->build_scratch.allocated_bytes / mib, memory.allocation_bytes / mib, memory.block_bytes / mib,
		local.available ? local.usage / mib : -1.0);
}


void writeRayCounts(std::ostream& out, const IRenderer& renderer, size_t index, uint64_t expected)
{
	const auto stats = renderer.getRayTraceStats();
	if (!stats || stats->frame != expected) throw std::runtime_error("Missing or stale tracing counters");
	const auto& stages = stats->stages;
	constexpr uint32_t pixels = 1920 * 1080;
	if (stages[static_cast<size_t>(ERayTraceStage::kDiffusePrimary)].submitted != pixels ||
		stages[static_cast<size_t>(ERayTraceStage::kSpecularPrimary)].submitted != pixels ||
		stages[static_cast<size_t>(ERayTraceStage::kGiPrimary)].submitted != 0)
		throw std::runtime_error("Unexpected primary ray budget");

	for (size_t i = 0; i < stages.size(); ++i)
	{
		const auto& s = stages[i];
		if (s.hits > s.valid || s.valid > s.submitted || s.csm_resolved > s.submitted)
			throw std::runtime_error("Invalid ray counts");
		out << kViews[index / kTicksPerView].name << '\t' << index % kTicksPerView << '\t' << expected << '\t'
			<< kRayTraceZones[i] << '\t' << s.submitted << '\t' << s.valid << '\t' << s.hits << '\t' << s.csm_resolved << '\n';
	}
}


void run(IRenderDevice& device, const char* data, std::ostream& out, bool counts)
{
	const auto settings = benchmarkSettings();
	auto renderer = IRenderer::create<EShadingTechnique::kDeferred>(device, settings);
	auto& resources = device.getResourceManager();
	auto output = resources.createUniqueTexture({ settings.render_width, settings.render_height, 1, 1, kBackBufferFormat, true });
	if (!renderer || !output) throw std::runtime_error("Renderer initialization failed");
	test::checkRequestedTracing(*renderer);
	const auto requested = renderer->getRayTracingSelection().requested;
	if (requested == ERayTracingRequest::kAuto) throw std::runtime_error("Select a specific tracing backend");
	auto level = scene::SceneLoader::loadFromFile("intel_sponza", data);
	if (!level || !level->hasCamera()) throw std::runtime_error("Missing Intel Sponza or camera");
	if (const auto fence = renderer->prepareSceneResources(*level))
	{
		if (!device.waitForDirectQueue(fence)) throw std::runtime_error("Scene upload failed");
	}
	renderer->setPassSettings(settings.passes);
	uint64_t last_frame = 0;
	size_t recorded = 0;
	if (counts)
	{
		renderer->setRayTraceStatsEnabled(true);
		out << "view\ttick\tframe\tstage\tsubmitted\tvalid\thits\tcsm_resolved\n";
	}
	else out << std::setprecision(16) << kTimingHeader << '\n';
	for (const auto& view : kViews)
	{
		renderer->invalidateMotionHistory();
		renderer->invalidateExposureHistory();
		std::deque<PendingFrame> pending;
		for (int tick = 0; tick < kTicksPerView; ++tick)
		{
			const auto camera = cameraFor(level->getCamera(), view, tick);
			renderer->render(*level, camera, *output, ERenderOutput::kTexture, 1.f / kFramesPerSecond);
			const auto& graph = renderer->getPassMapFrameGraph();
			const auto& status = renderer->getPassFrameStatus();
			if (device.hasSubmissionFailure() || !graph.recording.issues.empty() || !graph.gpu || !graph.recording.list_timings ||
				status.gi_method != EGlobalIlluminationMethod::kSoftwarePixels || status.reflection_method != EReflectionMethod::kSoftware)
				throw std::runtime_error("Incomplete traced frame");
			test::checkTracingQueues(*renderer);
			if (tick == 0) std::puts(translateRayTracingBackendToString(renderer->getRayTracingSelection().active));
			const auto fence = resources.deferredReleases().lastSubmission();
			if (counts)
			{
				// Readbacks are collected at the start of the next render. Complete each submission before then.
				if (last_frame) writeRayCounts(out, *renderer, recorded++, last_frame);
				last_frame = graph.gpu->getId();
				if (!last_frame) throw std::runtime_error("Invalid ray counter frame ID");
				if (!device.waitForDirectQueue(fence)) throw std::runtime_error("Ray counter fence failed");
				device.collectGpuTimings();
			}
			else
			{
				// Keep two frames in flight for timing. No ray counters or color readbacks in this mode.
				pending.push_back({ tick, fence, graph.gpu, graph.recording.list_timings });
				if (pending.size() >= 2) collect(device, pending, view.name, out);
			}
			if (tick == 0 || tick == kWarmup - 1 || tick == kWarmup + kMotion - 1) report(device, *renderer, view.name, tick);
		}
		while (!pending.empty()) collect(device, pending, view.name, out);
		out.flush();
		if (!out) throw std::runtime_error("Cannot write benchmark data");
		report(device, *renderer, view.name, kTicksPerView - 1);
	}
	if (counts)
	{
		// Drain only after all views so that their frame numbers and sampling patterns match the timing route.
		const auto camera = cameraFor(level->getCamera(), kViews[std::size(kViews) - 1], kTicksPerView - 1);
		renderer->render(*level, camera, *output, ERenderOutput::kTexture, 1.f / kFramesPerSecond);
		if (device.hasSubmissionFailure() || !renderer->getPassMapFrameGraph().recording.issues.empty() ||
			!device.waitForDirectQueue(resources.deferredReleases().lastSubmission()))
			throw std::runtime_error("Cannot drain tracing counters");
		test::checkTracingQueues(*renderer);
		writeRayCounts(out, *renderer, recorded, last_frame);
	}
}

}  // namespace


int main(int argc, char** argv) try
{
	const bool counts = argc == 4 && std::string_view(argv[3]) == "--counts";
	if (argc != 3 && !counts) throw std::runtime_error("Usage: tracingbenchmark data-root output.tsv [--counts]");
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	core::Profiler::setLocalTimingEnabled(true);
	auto jobs = core::JobManager::create(3);
	IRenderDevice::CreationDesc desc{};
	desc.pipeline_jobs = jobs.get();
	desc.enable_debug_validation_layer = false;
	auto device = IRenderDevice::create<ERenderAPI::kD3D12>(desc);
	if (!device) throw std::runtime_error("Cannot create device");
	// Keep the last complete run intact if a device, frame or write fails.
	const std::filesystem::path target = argv[2];
	auto pending = target;
	pending += "." + std::to_string(_getpid()) + ".partial";
	std::ofstream out(pending);
	if (!out) throw std::runtime_error("Cannot create timing file");
	run(*device, argv[1], out, counts);
	out.close();
	if (!out) throw std::runtime_error("Cannot finish timing file");
	std::filesystem::rename(pending, target);
	std::puts(counts ? "PASS tracing counts" : "PASS tracing benchmark");
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
