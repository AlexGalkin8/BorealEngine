#include "rendergraph/framegraph.hpp"
#include "exposure.hpp"

#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/profiler.h>
#include <engine/render/renderer.h>

#include <algorithm>
#include <cmath>


namespace render {

namespace {

// Match the histogram dimensions in exposure_common.hlsli.
constexpr uint32_t kExposureBins = 64;
constexpr uint32_t kExposureGroups = 256;

struct ExposureResolveConstants
{
	float delta_seconds;
	float brighten_rate;
	float darken_rate;
	uint32_t has_previous_exposure;
};

static_assert(sizeof(ExposureResolveConstants) == 4 * sizeof(uint32_t));

}  // namespace


std::unique_ptr<Exposure> Exposure::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	ComputePipelineDesc desc = {};
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	desc.shader_state.shader_name = "postprocess/exposure/exposure_histogram";
	IPipelineState* histogram_pipeline = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(histogram_pipeline, "Failed to initialize exposure histogram pipeline");

	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 2 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ExposureResolveConstants) / sizeof(uint32_t));
	desc.shader_state.shader_name = "postprocess/exposure/exposure_resolve";
	IPipelineState* resolve_pipeline = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(resolve_pipeline, "Failed to initialize exposure resolve pipeline");

	auto exposure = std::unique_ptr<Exposure>(new Exposure(render_device, *histogram_pipeline, *resolve_pipeline));
	FrameTargetResize targets(render_device.getResourceManager());
	ITexture::Desc texture_desc = {};
	texture_desc.unordered_access = true;
	texture_desc.width = 1;
	texture_desc.height = 1;
	texture_desc.format = ETextureFormat::kRGBA32_Float;
	targets.allocate(exposure->first_exposure_, texture_desc, "ExposureHistoryA", EGpuMemoryGroup::kPostprocess);
	targets.allocate(exposure->second_exposure_, texture_desc, "ExposureHistoryB", EGpuMemoryGroup::kPostprocess);
	ASSERT_MSG_RETURN_NULL(targets.apply(), "Failed to allocate exposure textures");
	return exposure;
}


bool Exposure::addPasses(FrameGraph& targets, const ITexture* temporal, const PostprocessSettings& settings,
	EDebugRenderView debug_view, float delta_seconds, ExposureFrame& frame)
{
	const bool taa_debug = temporal && settings.anti_aliasing.taa_debug_view != ETaaDebugView::kOff;
	const bool automatic = settings.isAutoExposureActive();
	if (!automatic)
	{
		invalidateHistory();
	}

	// Debug views pause adaptation without replacing the last valid measurement.
	const bool expose_debug_lighting = debug_view == EDebugRenderView::kScreenSpaceReflectionColor ||
		debug_view == EDebugRenderView::kSoftwareSpecularContribution ||
		debug_view == EDebugRenderView::kDirectOnly || debug_view == EDebugRenderView::kDiffuseIblOnly ||
		debug_view == EDebugRenderView::kIndirectOnly || debug_view == EDebugRenderView::kSoftwareGiSkyBounce ||
		debug_view == EDebugRenderView::kSsgiRaw;
	const bool final_color = settings.enabled && debug_view == EDebugRenderView::kFinal && !taa_debug;
	frame = {};
	frame.debug_lighting = expose_debug_lighting;
	if (settings.exposure.enabled && (final_color || expose_debug_lighting))
	{
		frame.multiplier = std::exp2(settings.exposure.ev);
	}
	if (!automatic || !final_color) return true;
	const float brighten_rate = settings.exposure.brighten_rate;
	const float darken_rate = settings.exposure.darken_rate;
	ITexture& next_exposure = current_exposure_ == first_exposure_.get() ? *second_exposure_ : *first_exposure_;
	frame.adapted = &next_exposure;
	auto& graph = targets.graph;
	const ExposureResolveConstants constants = {
		std::isfinite(delta_seconds) ? std::max(delta_seconds, 0.0f) : 0.0f,
		std::clamp(std::isfinite(brighten_rate) ? brighten_rate : kDefaultExposureBrightenRate,
			kMinExposureAdaptationRate, kMaxExposureAdaptationRate),
		std::clamp(std::isfinite(darken_rate) ? darken_rate : kDefaultExposureDarkenRate, kMinExposureAdaptationRate, kMaxExposureAdaptationRate),
		current_exposure_ ? 1u : 0u
	};

	ITexture::Desc desc{};
	desc.width = kExposureBins;
	desc.height = kExposureGroups;
	desc.format = ETextureFormat::kR32_Float;
	desc.unordered_access = true;
	const auto histogram = graph.createTexture("ExposureHistogram", desc, EGpuMemoryGroup::kPostprocess);
	const auto output = graph.importTexture("Adapted exposure", next_exposure);
	const auto readSource = [&](RenderGraphBuilder& builder)
	{
		if (temporal) graph.read(builder, "TAA color", *temporal);
		else
		{
			builder.read(targets.scene_color);
			builder.read(targets.hdr);
			targets.readReflections(builder);
		}
	};
	return graph.addPass("Exposure histogram", [&](RenderGraphBuilder& builder)
	{
		readSource(builder);
		builder.singleDispatch();
		builder.write(histogram, EResourceState::kUnorderedAccess);
	}, [this, &targets, temporal, histogram](RenderGraphContext& context)
	{
		auto& commands = context.commands;
		const auto& scene_color_hdr = temporal ? *temporal : *targets.postprocess_color;
		commands.setPipelineState(histogram_pipeline_);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&scene_color_hdr),
			DescriptorResource::textureUAV(context.getTexture(histogram)) });
		commands.dispatch(kExposureGroups, 1, 1);
	}) && graph.addPass("Exposure", [&](RenderGraphBuilder& builder)
	{
		builder.read(histogram, EResourceState::kShaderResource);
		if (current_exposure_) builder.read(graph.importTexture("Previous exposure", *current_exposure_));
		else readSource(builder);
		builder.singleDispatch();
		builder.write(output, EResourceState::kUnorderedAccess);
	}, [this, &next_exposure, &targets, temporal, constants, histogram](RenderGraphContext& context)
	{
		PROFILE_CPU("Exposure");
		const auto& previous_exposure = current_exposure_ ? *current_exposure_ : (temporal ? *temporal : *targets.postprocess_color);
		auto& commands = context.commands;
		commands.setPipelineState(resolve_pipeline_);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&context.getTexture(histogram)), DescriptorResource::textureSRV(&previous_exposure),
			DescriptorResource::textureUAV(next_exposure)
		});
		commands.setComputeRoot32BitConstants(1, sizeof(ExposureResolveConstants) / sizeof(uint32_t), &constants);
		commands.dispatch(1, 1, 1);
		current_exposure_ = &next_exposure;
	});
}


void Exposure::invalidateHistory()
{
	current_exposure_ = nullptr;
}


Exposure::Exposure(IRenderDevice& render_device, IPipelineState& histogram_pipeline, IPipelineState& resolve_pipeline)
	: render_device_(render_device)
	, histogram_pipeline_(histogram_pipeline)
	, resolve_pipeline_(resolve_pipeline)
{}

}  // namespace render
