#include "rendergraph/framegraph.hpp"
#include "framecontext.hpp"
#include <engine/scene/camera.h>
#include "taapass.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"

#include <engine/core/utility/profiler.h>

#include <utility>


namespace render {

static constexpr uint32_t kTaaJitterSampleCount = 8;


static float halton(uint32_t index, uint32_t base)
{
	float result = 0.0f;
	float fraction = 1.0f;
	while (index > 0)
	{
		fraction /= static_cast<float>(base);
		result += fraction * static_cast<float>(index % base);
		index /= base;
	}
	return result;
}


std::unique_ptr<ITaaPass> ITaaPass::create(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation)
{
	if (implementation == ETaaImplementation::kCompute)
	{
		return create<ETaaImplementation::kCompute>(render_device, pipeline_state_manager);
	}
	return create<ETaaImplementation::kRaster>(render_device, pipeline_state_manager);
}


void ITaaPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.render_target = implementation_ == ETaaImplementation::kRaster;
	desc.unordered_access = implementation_ == ETaaImplementation::kCompute;
	for (History& history : history_)
	{
		desc.format = kSceneLightingFormat;
		targets.allocate(history.color, desc, "TAA History Color", EGpuMemoryGroup::kPostprocess);
		desc.format = kTaaHistoryDepthFormat;
		targets.allocate(history.depth, desc, "TAA History Depth", EGpuMemoryGroup::kPostprocess);
	}
}


void ITaaPass::releaseTargets()
{
	invalidateHistory();
	auto& releases = render_device_.getResourceManager().deferredReleases();
	const auto last_use = releases.lastSubmission();
	for (History& history : history_)
	{
		releases.retire(std::move(history.color), last_use);
		releases.retire(std::move(history.depth), last_use);
	}
}


void ITaaPass::invalidateHistory()
{
	history_valid_ = false;
	write_index_ = 0;
	jitter_index_ = 0;
	previous_jitter_uv_ = {};
}


math::Vector2 ITaaPass::getJitterPixels() const
{
	const uint32_t sample = jitter_index_ + 1;
	return { halton(sample, 2) - 0.5f, halton(sample, 3) - 0.5f };
}


bool ITaaPass::addTemporalPass(FrameGraph& targets, const FrameContext& frame, const ITexture*& output)
{
	auto& graph = targets.graph;
	const bool compute = implementation_ == ETaaImplementation::kCompute;
	const char* name = compute ? "Compute TAA" : "Raster TAA";
	const History& write = history_[write_index_];
	const History& read = history_[1 - write_index_];
	ITexture& output_color = *write.color;
	ITexture& output_depth = *write.depth;
	const EResourceState write_state = compute ? EResourceState::kUnorderedAccess : EResourceState::kRenderTarget;
	output = &output_color;
	return graph.addPass(name, [&](RenderGraphBuilder& builder)
	{
		builder.read(targets.scene_color);
		builder.read(targets.hdr);
		targets.readReflections(builder);
		builder.read(targets.colors[3]);
		builder.read(targets.depth, EResourceState::kShaderResource);
		if (history_valid_)
		{
			builder.read(graph.importTexture("Previous TAA color", *read.color), EResourceState::kShaderResource);
			builder.read(graph.importTexture("Previous TAA depth", *read.depth), EResourceState::kShaderResource);
		}
		builder.write(graph.importTexture("TAA color", output_color), write_state);
		builder.write(graph.importTexture("TAA depth", output_depth), write_state);
	}, [&, this, name](RenderGraphContext& context)
	{
		PROFILE_CPU(name);
		const auto gbuffer = frame.resources.getGBuffer();
		const TaaInputs inputs{ *targets.postprocess_color, gbuffer.depth, gbuffer.motion, frame.view.jitter_pixels,
			frame.view.camera.getNearPlane(), frame.view.camera.getFarPlane() };
		const ITexture& previous_color = history_valid_ ? *read.color : inputs.color;
		const ITexture& previous_depth = history_valid_ ? *read.depth : inputs.depth;
		const math::Vector2 jitter_uv = {
			inputs.jitter_pixels.x / static_cast<float>(output_color.getWidth()),
			inputs.jitter_pixels.y / static_cast<float>(output_color.getHeight())
		};
		const TaaConstants constants = { jitter_uv, jitter_uv - previous_jitter_uv_, history_valid_ ? 1u : 0u, inputs.near_plane, inputs.far_plane };
		recordResolve(context.commands, output_color, output_depth, { inputs, previous_color, previous_depth }, constants);
		history_valid_ = true;
		previous_jitter_uv_ = jitter_uv;
		write_index_ = 1 - write_index_;
		jitter_index_ = (jitter_index_ + 1) % kTaaJitterSampleCount;
	});
}


ITaaPass::ITaaPass(IRenderDevice& render_device, ETaaImplementation implementation)
	: render_device_(render_device)
	, implementation_(implementation)
{}

}  // namespace render
