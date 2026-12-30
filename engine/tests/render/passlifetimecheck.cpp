#include <engine/core/jobs/jobmanager.h>
#include <engine/render/interface/gpuresourcemanager.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>

#include "passes/lighting/direct/directlighting.hpp"

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <vector>


namespace {

using namespace render;
using Pass = ERenderPass;
using State = ERenderPassStatus;
using View = EDebugRenderView;


bool checkShadowSlots(GpuResourceManager& resources)
{
	const auto buffer = resources.createUniqueBuffer({ 256, 0, 0, EBufferUsage::kConstant }, EGpuMemoryGroup::kLighting);
	if (!buffer) return false;
	std::vector<scene::PointLight> lights(scene::kMaxPointLights);
	constexpr uint32_t last = scene::kMaxPointLights - 1;
	lights[last].source_radius = 2.0f;
	lights[last].radius = 1.0f;
	// Distance order differs from scene order. Indices 0 and 3 share one packed word.
	PointShadowMaps maps{};
	maps[0] = { last, 0.12f };
	maps[1] = { 3, 0.04f };
	maps[2] = { 0, 0.03f };
	ShadowSettings settings{};
	settings.point_filtering = true;
	settings.point_pcss = true;
	DirectLightingBindings bindings{ *buffer, nullptr, nullptr, scene::kMaxPointLights, 0, maps };
	bindings.bindPointShadows(lights, settings);
	const auto slot = [&](uint32_t index)
	{
		return unpackPointShadowSlot(bindings.slots[index / kPointShadowSlotsPerWord], index);
	};
	return slot(last) == 1 && slot(3) == 2 && slot(0) == 3 && slot(1) == 0 &&
		bindings.near_planes[1] == 0.04f && bindings.source_radii[0] == 1.0f;
}


bool checkHistory(GpuResourceManager& resources, uint32_t width, uint32_t height)
{
	uint32_t colors = 0;
	uint32_t depths = 0;
	uint64_t bytes = 0;
	for (const auto& entry : resources.getGpuMemoryBreakdown())
	{
		if (entry.group != EGpuMemoryGroup::kPostprocess) continue;
		if (entry.name == "TAA History Color") ++colors;
		else if (entry.name == "TAA History Depth") ++depths;
		else continue;
		if (entry.width != width || entry.height != height) return false;
		bytes += entry.bytes;
	}
	std::printf("TAA history %ux%u: %u color, %u depth, %llu bytes\n", width, height, colors, depths, bytes);
	const auto expected = width ? 2u : 0u;
	return colors == expected && depths == expected;
}


int run(IRenderDevice& device)
{
	RenderSettings settings{};
	settings.render_width = 1920;
	settings.render_height = 1080;
	auto& passes = settings.passes;
	passes.indirect_diffuse.enabled = false;
	passes.indirect_diffuse.sky_visibility = false;
	passes.indirect_specular.ssr = false;
	passes.indirect_specular.software_specular = false;
	auto& resources = device.getResourceManager();
	if (!checkShadowSlots(resources)) return 21;
	auto renderer = IRenderer::create<EShadingTechnique::kDeferred>(device, settings);
	if (!renderer || !checkHistory(resources, 0, 0)) return 3;
	const auto createOutput = [&](uint32_t width, uint32_t height)
	{
		return resources.createUniqueTexture({ width, height, 1, 1, kBackBufferFormat, true });
	};
	auto output = createOutput(settings.render_width, settings.render_height);
	if (!output) return 4;

	scene::Scene scene("Pass lifetime");
	scene.setHasDirectionalLight(true);
	if (!scene.insertLight(scene::PointLight{})) return 5;
	scene::Camera camera;
	camera.setPerspective(1.0f, 16.f / 9.f, 0.1f, 100.f);
	const auto frame = [&](View view)
	{
		renderer->setPassSettings(passes);
		renderer->setDebugView(view);
		renderer->render(scene, camera, *output, ERenderOutput::kTexture);
		device.waitForDirectQueue(resources.deferredReleases().lastSubmission());
		resources.deferredReleases().collect();
		return renderer->getPassFrameStatus();
	};

	const auto& graph = renderer->getPassMapFrameGraph().recording;
	const auto recorded = [&](std::string_view name)
	{
		return std::ranges::any_of(graph.nodes, [name](const auto& node) { return node.name == name; });
	};
	const auto readsHistory = [&](bool expected)
	{
		const auto imported = [&](std::string_view name)
		{
			return std::ranges::any_of(graph.resources, [name](const auto& resource) { return resource.name == name; });
		};
		return imported("Previous TAA color") == expected && imported("Previous TAA depth") == expected;
	};
	const auto first = frame(View::kFinal);
	if (!recorded("FXAA") || !recorded("DirectionalShadow") || !recorded("PointShadow")) return 22;
	if (first.get(Pass::kFxaa) != State::kScheduled || first.get(Pass::kTaa) != State::kDisabled ||
		first.get(Pass::kPointShadows) != State::kScheduled || first.get(Pass::kDirectionalShadows) != State::kScheduled) return 6;
	for (auto view : { View::kDiffuseIblOnly, View::kSoftwareGiSkyBounce })
	{
		const auto isolated = frame(view);
		if (recorded("DirectionalShadow") || recorded("PointShadow") || recorded("Build shadow draw commands")) return 23;
		if (isolated.get(Pass::kPointShadows) != State::kDebugView || isolated.get(Pass::kDirectionalShadows) != State::kDebugView) return 7;
	}
	scene.setPointShadowMapBudget(0);
	if (frame(View::kFinal).get(Pass::kPointShadows) != State::kShadowBudgetZero) return 8;
	passes.shadows.point = false;
	passes.shadows.directional = false;
	auto& aa = passes.postprocess.anti_aliasing;
	aa.taa = true;
	aa.fxaa = false;
	if (frame(View::kFinal).get(Pass::kTaa) != State::kScheduled || !checkHistory(resources, 1920, 1080)) return 9;
	if (!recorded("Raster TAA") || !readsHistory(false)) return 24;
	if (frame(View::kFinal).get(Pass::kTaa) != State::kScheduled || !readsHistory(true)) return 25;
	if (frame(View::kDepth).get(Pass::kTaa) != State::kDebugView || !checkHistory(resources, 1920, 1080)) return 10;
	if (frame(View::kFinal).get(Pass::kTaa) != State::kScheduled || !readsHistory(false)) return 11;
	renderer->resize(640, 360);
	output = createOutput(640, 360);
	if (!output || !checkHistory(resources, 640, 360)) return 12;
	renderer->setTaaImplementation(ETaaImplementation::kCompute);
	if (renderer->getRenderSettings().taa_implementation != ETaaImplementation::kCompute ||
		frame(View::kFinal).get(Pass::kTaa) != State::kScheduled || !checkHistory(resources, 640, 360)) return 13;
	if (!recorded("Compute TAA") || !readsHistory(false)) return 26;
	aa.fxaa = true;
	if (frame(View::kFinal).get(Pass::kTaa) != State::kUsingFxaa || !checkHistory(resources, 0, 0)) return 14;
	renderer->setTaaImplementation(ETaaImplementation::kRaster);
	if (!checkHistory(resources, 0, 0)) return 15;
	for (auto method : { EAmbientOcclusion::kRaster, EAmbientOcclusion::kCompute, EAmbientOcclusion::kXeGtao })
	{
		renderer->setAmbientOcclusion(method);
		const auto ao = frame(View::kAmbientOcclusion);
		if (ao.ao_method != method || ao.get(Pass::kSsao) != State::kDebugOutput) return 16;
		renderer->setPassResourcePreview(EPassMapResource::kSsao);
		renderer->render(scene, camera, *output, ERenderOutput::kTexture);
		device.waitForDirectQueue(resources.deferredReleases().lastSubmission());
		if (renderer->getPassFrameStatus().get(Pass::kSsao) != State::kDebugOutput) return 17;
	}
	passes.geometry.gbuffer = false;
	if (frame(View::kAmbientOcclusion).get(Pass::kSsao) != State::kNeedsGBuffer) return 18;
	passes.geometry.gbuffer = true;
	aa.fxaa = false;
	passes.postprocess.exposure.automatic = true;
	const auto resumed = frame(View::kFinal);
	if (resumed.get(Pass::kExposure) != State::kScheduled || !checkHistory(resources, 640, 360)) return 19;
	passes.postprocess.enabled = false;
	if (frame(View::kFinal).get(Pass::kTaa) != State::kNeedsPostprocess || !checkHistory(resources, 0, 0)) return 20;
	return 0;
}

}  // namespace


int main()
{
	auto jobs = core::JobManager::create(3);
	if (!jobs) return 1;
	render::IRenderDevice::CreationDesc settings{};
	settings.pipeline_jobs = jobs.get();
	auto device = render::IRenderDevice::create<render::ERenderAPI::kD3D12>(settings);
	if (!device) return 2;
	const int result = run(*device);
	std::printf("Pass lifetime check: %d\n", result);
	return result;
}
