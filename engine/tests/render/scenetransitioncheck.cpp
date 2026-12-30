#include "interface/d3d12/d3d12renderdevice.hpp"
#include "../../source/engine/source/debug/passcontrols.hpp"

#include <engine/core/jobs/jobmanager.h>
#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/gpuresourcemanager.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/interface/texturereadback.h>
#include <engine/render/renderer.h>
#include <engine/scene/actor.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>


namespace {

using namespace render;
using Pass = ERenderPass;
using Status = ERenderPassStatus;


void check(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}


bool hasNode(const GraphRecording& graph, std::string_view name)
{
	return std::ranges::any_of(graph.nodes, [name](const auto& node) { return !node.group && node.name == name; });
}


void checkGraphControls(const IRenderer& renderer)
{
	const auto& frame = renderer.getPassMapFrameGraph();
	const auto& graph = frame.recording;
	const auto& status = renderer.getPassFrameStatus();
	check(!graph.nodes.empty() && graph.issues.empty(), "Frame graph issue");
	const auto owner = [&](std::string_view name) { return engine::getGraphPassOwner(name, frame.settings, status); };
	if (hasNode(graph, "Build shadow draw commands"))
	{
		const auto pass = hasNode(graph, "DirectionalShadow") ? Pass::kDirectionalShadows : Pass::kPointShadows;
		check(owner("Build shadow draw commands") == pass, "Shadow batch opened the wrong controls");
		check(engine::wasPassScheduled(status.get(pass)), "Shadow batch assigned to an inactive pass");
	}
	if (hasNode(graph, "Postprocess"))
	{
		const auto index = static_cast<size_t>(EPassMapResource::kToneMappedColor);
		const bool mapped = renderer.getPassMapResourceInfos()[index].isTexture();
		check(mapped == engine::wasPassScheduled(status.get(Pass::kToneMapping)), "Tone mapping status disagrees with output");
		check(owner("Postprocess") == (mapped ? Pass::kToneMapping : Pass::kPostprocess), "Incorrect postprocess controls");
	}
	for (const auto& node : graph.nodes)
	{
		if (node.group || node.name == "Render target previews" || node.name == "Pass resource preview" ||
			node.name == "Pixel inspector readback") continue;
		if (owner(node.name) == Pass::kCount) throw std::runtime_error("Missing controls for " + node.name);
	}
}


void reportMemory(IRenderDevice& device, IRenderer& renderer, const char* label)
{
	const auto memory = device.getGpuAllocatorStatistics();
	const auto cache = renderer.getResourceCacheStats();
	constexpr double mib = 1024.0 * 1024.0;
	std::printf("%s GPU %.2f MiB (blocks %.2f), upload %.2f, models %llu, textures %llu, geometry %.2f, textures %.2f, "
		"loads %llu, uploads %llu, hits %llu, evicted %llu\n",
		label, memory.gpu.allocation_bytes / mib, memory.gpu.block_bytes / mib, memory.upload.allocation_bytes / mib, cache.models,
		cache.textures, cache.geometry_bytes / mib, cache.texture_bytes / mib, cache.model_loads, cache.texture_uploads,
		cache.model_hits, cache.evictions);
}


std::vector<uint8_t> readFrame(IRenderDevice& device, ITexture& output, ITextureReadback& readback)
{
	ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Scene transition readback");
	check(commands != nullptr, "Could not begin the scene transition readback");
	commands->requireTextureState(output, EResourceState::kCopySrc);
	device.copyTextureToReadback(*commands, output, readback);
	check(device.submitCommandList(*commands), "Could not submit the scene transition readback");
	const QueueFence fence = device.executeCommandLists(ECommandListType::kDirect);
	check(fence.valid() && device.waitForFence(fence), "Scene transition readback did not complete");

	std::vector<uint8_t> rgb;
	rgb.reserve(output.getWidth() * output.getHeight() * 3);
	auto map = readback.map();
	check(map.data != nullptr, "Could not read the display output");
	uint64_t total = 0;
	for (uint32_t y = 0; y < output.getHeight(); ++y)
	{
		auto* row = reinterpret_cast<const uint8_t*>(map.data + y * map.row_pitch);
		for (uint32_t x = 0; x < output.getWidth(); ++x)
		{
			for (uint32_t channel = 0; channel < 3; ++channel)
			{
				rgb.push_back(row[x * 4 + channel]);
				total += rgb.back();
			}
		}
	}
	readback.unmap();
	check(total != 0, "Empty frame");
	std::printf("Mean RGB8 %.4f\n", double(total) / rgb.size());
	return rgb;
}


void run(IRenderDevice& device, const char* data, std::string_view mode)
{
	const bool dynamic = mode == "--dynamic" || mode == "--native-dynamic";
	const bool native = mode == "--native" || mode == "--native-repeat" || mode == "--native-dynamic";
	const bool full = mode == "--full" || native;
	RenderSettings settings{};
	settings.render_width = native ? 1920 : 160;
	settings.render_height = native ? 1080 : 90;
	std::printf("Target %u x %u\n", settings.render_width, settings.render_height);
	auto& passes = settings.passes;
	passes.indirect_diffuse.bounces = 2;
	passes.indirect_diffuse.brdf_bounces = true;
	passes.indirect_diffuse.software_gi = true;
	passes.indirect_specular.software_specular = true;
	passes.indirect_specular.ssr = false;
	passes.postprocess.anti_aliasing.taa = true;
	passes.postprocess.anti_aliasing.fxaa = false;
	passes.postprocess.exposure.automatic = false;
	auto& resources = device.getResourceManager();
	auto renderer = IRenderer::create<EShadingTechnique::kDeferred>(device, settings);
	auto output = resources.createUniqueTexture({ settings.render_width, settings.render_height, 1, 1, kBackBufferFormat, true });
	check(renderer && output && output->getDesc().format == ETextureFormat::kRGBA8_Unorm, "Renderer initialization failed");
	auto readback = device.createTextureReadback(*output);
	check(readback != nullptr, "Cannot create readback");
	std::unique_ptr<scene::Scene> current;
	const auto activate = [&](const char* name)
	{
		std::printf("Loading %s\n", name);
		auto next = scene::SceneLoader::loadFromFile(name, data, nullptr, renderer->snapshotCpuAssets());
		check(next && next->hasCamera(), "Scene load failed");
		if (dynamic)
		{
			next->setEnvironmentPath((std::filesystem::path(data) / "hdri/kloppenheim_05_sky_only_4k.btex").string());
			next->setDiffuseIblIntensity(1.0f);
			next->setHasDirectionalLight(true);
			next->getDirectionalLight().enabled = true;
			scene::PointLight light;
			light.position = { 0.f, 3.f, 0.f };
			light.radius = 12.f;
			light.intensity = 30.f;
			check(next->insertLight(light, 0), "Cannot insert a light");
		}
		const auto upload = renderer->prepareSceneResources(*next);
		if (upload) device.waitForDirectQueue(upload);
		reportMemory(device, *renderer, "Prepared");
		current = std::move(next);
		current->getCamera().setAspect(float(settings.render_width) / settings.render_height);
		passes.postprocess.exposure.ev = current->getExposureEv();
		renderer->setPassSettings(passes);
		renderer->invalidateMotionHistory();
		renderer->invalidateExposureHistory();
	};
	const auto render = [&](EDebugRenderView view, EPassMapResource preview = EPassMapResource::kNone)
	{
		if (preview == EPassMapResource::kNone) renderer->setDebugView(view);
		else renderer->setPassResourcePreview(preview);
		renderer->setPassSettings(passes);
		renderer->render(*current, current->getCamera(), *output, ERenderOutput::kTexture);
		device.waitForDirectQueue(resources.deferredReleases().lastSubmission());
		resources.deferredReleases().collect();
		checkGraphControls(*renderer);
		return readFrame(device, *output, *readback);
	};
	const auto frame = [&](const char* label, bool previous)
	{
		render(EDebugRenderView::kFinal);
		const auto& graph = renderer->getPassMapFrameGraph().recording;
		const auto& status = renderer->getPassFrameStatus();
		const auto imported = [&](std::string_view name)
		{
			return std::ranges::any_of(graph.resources, [name](const auto& entry) { return entry.name == name; });
		};
		std::printf("Frame %s GI %u spec %u AO %u sun %u point %u previous %u issues %zu\n", label,
			unsigned(status.gi_method), unsigned(status.reflection_method), unsigned(status.get(Pass::kSsao)),
			unsigned(status.get(Pass::kDirectionalShadows)), unsigned(status.get(Pass::kPointShadows)),
			unsigned(imported("Previous TAA color")), graph.issues.size());
		check(status.get(Pass::kTaa) == Status::kScheduled, "TAA missing");
		if (dynamic)
		{
			const auto ao = passes.indirect_diffuse.sky_visibility ? Status::kUsingTracedSky : Status::kScheduled;
			check(status.get(Pass::kSsao) == ao, "AO and sky visibility disagree");
			check(status.get(Pass::kDirectionalShadows) == Status::kScheduled, "Directional shadows missing");
			check(status.get(Pass::kPointShadows) == Status::kScheduled, "Point shadows missing");
			check(status.gi_method == EGlobalIlluminationMethod::kSoftwarePixels, "Software GI missing");
			check(status.reflection_method == EReflectionMethod::kSoftware, "Software reflections missing");
		}
		check(imported("Previous TAA color") == previous && imported("Previous TAA depth") == previous, "Incorrect TAA history");
		reportMemory(device, *renderer, label);
	};

	if (!dynamic)
	{
		const char* route[] = { full ? "intel_sponza" : "test_pbr_material", full ? "village_street" : "directional_shadows", "many_lights" };
		const size_t rounds = mode == "--repeat" ? 20 : (mode == "--native-repeat" ? 3 : 1);
		for (size_t stop = 0; stop <= rounds * std::size(route); ++stop)
		{
			const auto before = renderer->getResourceCacheStats();
			activate(route[stop % std::size(route)]);
			const auto after = renderer->getResourceCacheStats();
			if (stop >= std::size(route) && !after.evictions)
			{
				check(after.model_hits > before.model_hits && after.model_loads == before.model_loads, "Model cache miss on return");
				check(after.texture_uploads == before.texture_uploads, "Repeated texture upload on return");
			}
			frame("first", false);
			frame("second", true);
			frame("third", true);
		}
		return;
	}

	activate("test_pbr_material");
	const auto& actors = current->getStaticMeshActors();
	const auto found = std::ranges::find_if(actors, [](const auto& actor)
	{
		return actor->getName() == "sphere_mat_roughness_3";
	});
	check(found != actors.end(), "Missing roughness test sphere");
	const auto& actor = *found;
	actor->setMobility(scene::EMobility::kMovable);
	const auto original = actor->getTransform().position;
	auto light = current->getStandalonePointLights().at(0);
	std::printf("Actor %s count %zu\n", actor->getName().c_str(), actors.size());
	frame("first", false);
	frame("second", true);
	for (int step = 0; step < 3; ++step)
	{
		auto position = actor->getTransform().position;
		position.x += .25f;
		actor->setPosition(position);
		frame("object", true);
		light.position.x += .8f;
		check(current->updateLight(light), "Point light change failed");
		frame("point", true);
		current->getDirectionalLight().direction_to_light = { .4f + .2f * step, .8f, -.3f };
		frame("sun", true);
	}
	passes.indirect_diffuse.sky_visibility = false;
	frame("irradiance", true);
	passes.indirect_diffuse.sky_visibility = true;
	frame("traced", true);
	renderer->invalidateMotionHistory();
	frame("cut", false);
	frame("resumed", true);

	// Only count shadow changes on receivers whose depth and normal stayed put.
	passes.shadows.directional_filter_limit = EDirectionalFilterLimit::kHard;
	actor->setPosition(original);
	const auto before = render(EDebugRenderView::kShadowVisibility);
	const auto depth = render(EDebugRenderView::kDepth);
	const auto normals = render(EDebugRenderView::kWorldNormal);
	// Lift the sphere over a clear patch of floor so the shadow is visible even at 160 x 90.
	actor->setPosition(original + math::Vector3{ -0.5f, 0.2f, -0.5f });
	const auto after = render(EDebugRenderView::kShadowVisibility);
	const auto moved_depth = render(EDebugRenderView::kDepth);
	const auto moved_normals = render(EDebugRenderView::kWorldNormal);
	size_t changed = 0;
	for (size_t i = 0; i < before.size(); i += 3)
	{
		if (before[i] != after[i] && depth[i] != 0 && depth[i] == moved_depth[i] &&
			std::equal(normals.data() + i, normals.data() + i + 3, moved_normals.data() + i))
		{
			++changed;
		}
	}
	std::printf("Changed CSM receiver pixels %zu\n", changed);
	check(changed != 0, "Moving the sphere did not change shadows on stationary receivers");
	actor->setPosition(original);
	check(render(EDebugRenderView::kShadowVisibility) == before, "Restoring the sphere left stale CSM visibility");
	auto& sun = current->getDirectionalLight().direction_to_light;
	const auto direction = sun;
	sun.x = 0.2f;
	check(render(EDebugRenderView::kShadowVisibility) != before, "Moving the sun did not change CSM visibility");
	sun = direction;
	check(render(EDebugRenderView::kShadowVisibility) == before, "Restoring the sun left stale CSM visibility");

	passes.indirect_diffuse.sky_visibility = false;
	for (auto method : { EAmbientOcclusion::kXeGtao, EAmbientOcclusion::kCompute, EAmbientOcclusion::kRaster, EAmbientOcclusion::kXeGtao })
	{
		renderer->setAmbientOcclusion(method);
		const auto mask = render(EDebugRenderView::kAmbientOcclusion);
		check(renderer->getRenderSettings().ambient_occlusion == method, "AO implementation did not switch");
		check(renderer->getPassFrameStatus().get(Pass::kSsao) == Status::kDebugOutput, "AO debug pass missing");
		const auto [low, high] = std::minmax_element(mask.begin(), mask.end());
		check(*low != *high, "Constant AO mask");
	}
	auto& aa = passes.postprocess.anti_aliasing;
	aa.taa = false;
	aa.fxaa = true;
	render(EDebugRenderView::kFinal);
	const auto& status = renderer->getPassFrameStatus();
	check(status.get(Pass::kFxaa) == Status::kScheduled && status.get(Pass::kTaa) == Status::kDisabled, "FXAA switch failed");
	aa.fxaa = false;
	aa.taa = true;
	frame("TAA restart", false);
	frame("TAA reuse", true);

	const auto expect = [&](std::string_view name, Pass owner)
	{
		const auto& graph = renderer->getPassMapFrameGraph();
		check(hasNode(graph.recording, name), "Expected graph node missing");
		check(engine::getGraphPassOwner(name, graph.settings, renderer->getPassFrameStatus()) == owner, "Wrong graph controls");
	};
	renderer->setTaaImplementation(ETaaImplementation::kCompute);
	aa.taa_debug_view = ETaaDebugView::kHistoryDecision;
	render(EDebugRenderView::kFinal);
	expect("Compute TAA", Pass::kTaa);
	expect("Postprocess", Pass::kPostprocess);
	aa.taa_debug_view = ETaaDebugView::kOff;
	passes.postprocess.tone_mapping.enabled = false;
	render(EDebugRenderView::kFinal);
	expect("Postprocess", Pass::kPostprocess);
	passes.postprocess.tone_mapping.enabled = true;
	passes.direct.enabled = false;
	render(EDebugRenderView::kAlbedo);
	expect("Clear Scene Lighting", Pass::kDeferredLighting);
	expect("Resolve output", Pass::kPostprocess);
	passes.direct.enabled = true;
	passes.geometry.gbuffer = false;
	render(EDebugRenderView::kDepth);
	expect("Clear G-buffer", Pass::kGBuffer);
	passes.geometry.gbuffer = true;

	passes.indirect_diffuse.software_gi = false;
	passes.indirect_diffuse.ssgi = true;
	passes.indirect_specular.software_specular = false;
	passes.indirect_specular.ssr = true;
	render(EDebugRenderView::kFinal);
	expect("Screen-space global illumination", Pass::kGlobalIllumination);
	expect("Screen-space reflections", Pass::kSsr);

	renderer->setTargetViewerEnabled(true);
	renderer->inspectPixel(math::Vector2{ .5f, .5f });
	for (auto resource : { EPassMapResource::kGBufferAlbedo, EPassMapResource::kNone })
	{
		render(EDebugRenderView::kFinal, resource);
		check(hasNode(renderer->getPassMapFrameGraph().recording, "Pixel inspector readback"), "Pixel readback missing");
		render(EDebugRenderView::kFinal, resource);
		const auto& sample = renderer->getPixelSample();
		check(sample && sample->resource == resource && sample->width == settings.render_width && sample->height == settings.render_height &&
			sample->x == settings.render_width / 2 && sample->y == settings.render_height / 2, "Incorrect pixel sample");
		check(std::ranges::any_of(renderer->getTargetPreviews(), [](const auto& preview)
		{
			return preview.resource == EPassMapResource::kGBufferAlbedo && preview.image;
		}), "Albedo preview missing");
	}
	renderer->inspectPixel(std::nullopt);
	renderer->setTargetViewerEnabled(false);
	render(EDebugRenderView::kFinal);
	check(renderer->getTargetPreviews().empty() && !hasNode(renderer->getPassMapFrameGraph().recording, "Pixel inspector readback"),
		"Viewer passes survived shutdown");
	std::puts("PASS graph controls, previews and pixel inspection");
}

}  // namespace


int main(int argc, char** argv) try
{
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	const std::string_view mode = argc == 3 ? argv[2] : "";
	check(argc == 2 || mode == "--dynamic" || mode == "--native-dynamic" || mode == "--repeat" || mode == "--full" ||
		mode == "--native" || mode == "--native-repeat",
		"Usage: scenetransitioncheck data-root [--dynamic|--native-dynamic|--repeat|--full|--native|--native-repeat]");
	Microsoft::WRL::ComPtr<ID3D12Debug> debug;
	if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
	auto jobs = core::JobManager::create(3);
	IRenderDevice::CreationDesc desc{};
	desc.pipeline_jobs = jobs.get();
	auto device = IRenderDevice::create<ERenderAPI::kD3D12>(desc);
	check(device != nullptr, "Device creation failed");
	Microsoft::WRL::ComPtr<ID3D12InfoQueue> info;
	static_cast<D3D12RenderDevice&>(*device).getD3D12Device()->QueryInterface(IID_PPV_ARGS(&info));
	run(*device, argv[1], mode);
	if (info)
	{
		for (uint64_t i = 0; i < info->GetNumStoredMessages(); ++i)
		{
			SIZE_T size = 0;
			info->GetMessage(i, nullptr, &size);
			std::vector<char> data(size);
			auto* message = reinterpret_cast<D3D12_MESSAGE*>(data.data());
			check(SUCCEEDED(info->GetMessage(i, message, &size)), "Cannot read D3D12 validation message");
			check(message->Severity > D3D12_MESSAGE_SEVERITY_WARNING, message->pDescription);
		}
	}
	std::puts(info ? "PASS scene transitions with CPU validation" : "PASS scene transitions without validation");
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
