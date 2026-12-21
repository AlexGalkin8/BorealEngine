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
	desc.shader_state.shader_name = "exposure_histogram";
	IPipelineState* histogram_pipeline = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(histogram_pipeline, "Failed to initialize exposure histogram pipeline");

	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 2 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ExposureResolveConstants) / sizeof(uint32_t));
	desc.shader_state.shader_name = "exposure_resolve";
	IPipelineState* resolve_pipeline = pipeline_state_manager.createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(resolve_pipeline, "Failed to initialize exposure resolve pipeline");

	ITexture* histogram = nullptr;
	ITexture* first_exposure = nullptr;
	ITexture* second_exposure = nullptr;
	FrameTargetResize targets(render_device.getResourceManager());
	ITexture::Desc texture_desc = {};
	texture_desc.width = kExposureBins;
	texture_desc.height = kExposureGroups;
	texture_desc.format = ETextureFormat::kR32_Float;
	texture_desc.unordered_access = true;
	targets.allocate(histogram, texture_desc, "ExposureHistogram");
	texture_desc.width = 1;
	texture_desc.height = 1;
	texture_desc.format = ETextureFormat::kRGBA32_Float;
	targets.allocate(first_exposure, texture_desc, "ExposureHistoryA");
	targets.allocate(second_exposure, texture_desc, "ExposureHistoryB");
	ASSERT_MSG_RETURN_NULL(targets.apply(), "Failed to allocate exposure textures");
	return std::unique_ptr<Exposure>(
		new Exposure(render_device, *histogram_pipeline, *resolve_pipeline, *histogram, *first_exposure, *second_exposure));
}


Exposure::~Exposure()
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	resources.releaseTexture(histogram_);
	resources.releaseTexture(first_exposure_);
	resources.releaseTexture(second_exposure_);
}


ExposureFrame Exposure::prepare(const ITexture& color_hdr, const PostprocessSettings& settings, EDebugRenderView debug_view,
	bool taa_debug, float delta_seconds)
{
	const bool automatic = settings.enabled && settings.exposure && settings.auto_exposure && settings.tone_mapping;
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
	ExposureFrame frame;
	frame.debug_lighting = expose_debug_lighting;
	if (settings.exposure && (final_color || expose_debug_lighting))
	{
		frame.multiplier = std::exp2(settings.exposure_ev);
	}
	if (automatic && final_color)
	{
		frame.adapted = &meter(color_hdr, delta_seconds, settings.exposure_brighten_rate, settings.exposure_darken_rate);
	}
	return frame;
}


const ITexture& Exposure::meter(const ITexture& scene_color_hdr, float delta_seconds, float brighten_rate, float darken_rate)
{
	PROFILE_CPU("Exposure");
	ITexture& next_exposure = current_exposure_ == &first_exposure_ ? second_exposure_ : first_exposure_;

	// Bind an initialized SRV until the resolve has produced an exposure sample.
	const ITexture& previous_exposure = current_exposure_ ? *current_exposure_ : scene_color_hdr;
	const ExposureResolveConstants constants = {
		std::isfinite(delta_seconds) ? std::max(delta_seconds, 0.0f) : 0.0f,
		std::clamp(std::isfinite(brighten_rate) ? brighten_rate : kDefaultExposureBrightenRate,
			kMinExposureAdaptationRate, kMaxExposureAdaptationRate),
		std::clamp(std::isfinite(darken_rate) ? darken_rate : kDefaultExposureDarkenRate, kMinExposureAdaptationRate, kMaxExposureAdaptationRate),
		current_exposure_ ? 1u : 0u
	};

	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Exposure");
	commands.transitionTexture(histogram_, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
	commands.setPipelineState(histogram_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&scene_color_hdr), DescriptorResource::textureUAV(histogram_) });
	commands.dispatch(kExposureGroups, 1, 1);
	commands.transitionTexture(histogram_, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);

	commands.transitionTexture(next_exposure, EResourceState::kShaderResource, EResourceState::kUnorderedAccess);
	commands.setPipelineState(resolve_pipeline_);
	commands.setDescriptorSet(0, {
		DescriptorResource::textureSRV(&histogram_), DescriptorResource::textureSRV(&previous_exposure), DescriptorResource::textureUAV(next_exposure)
	});
	commands.setComputeRoot32BitConstants(1, sizeof(ExposureResolveConstants) / sizeof(uint32_t), &constants);
	commands.dispatch(1, 1, 1);
	commands.transitionTexture(next_exposure, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);

	current_exposure_ = &next_exposure;
	return next_exposure;
}


void Exposure::invalidateHistory()
{
	current_exposure_ = nullptr;
}


Exposure::Exposure(IRenderDevice& render_device, IPipelineState& histogram_pipeline, IPipelineState& resolve_pipeline,
	ITexture& histogram, ITexture& first_exposure, ITexture& second_exposure)
	: render_device_(render_device)
	, histogram_pipeline_(histogram_pipeline)
	, resolve_pipeline_(resolve_pipeline)
	, histogram_(histogram)
	, first_exposure_(first_exposure)
	, second_exposure_(second_exposure)
{}

}  // namespace render
