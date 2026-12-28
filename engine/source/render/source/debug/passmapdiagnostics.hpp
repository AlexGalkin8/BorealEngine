#pragma once

#include "passresourcepreview.hpp"
#include <engine/render/renderer.h>
#include <engine/render/interface/texturereadback.h>
#include "interface/gpuresourcemanager.h"

#include <engine/render/passmapresources.h>
#include <engine/render/renderpassstatus.h>

#include <optional>
#include <vector>


namespace render {

class ITexture;
struct PostprocessResult;
class ICommandList;
struct FrameContext;
struct FrameGraph;
class RenderGraphBuilder;
struct GeometryFrame;
struct LightingResult;

// Borrowed until record() returns. Null outputs denote passes that produced no resource this frame.
struct PassMapFrameInputs
{
	const FrameContext& context;
	const GeometryFrame& geometry;
	const LightingResult& lighting;
	const PostprocessResult& postprocess;
	bool gpu_culling_available;
	bool sorted_translucent;

	bool sortedOpaque() const;
};

struct PixelInspector
{
	UniqueTexture texel;
	std::unique_ptr<ITextureReadback> raw;
	std::unique_ptr<ITextureReadback> display;
	IRenderer::PixelSample pending;
	math::Vector2 cursor{};
	FenceValue fence = 0;
	bool sampling = false;
	bool copied = false;

	void collect(IRenderDevice& device, std::optional<IRenderer::PixelSample>& result);
	void sample(const PassResourcePreview& preview, ICommandList& commands, const ITexture& source, const ITexture& output);
};

struct PassMapDiagnostics
{
	PixelInspector inspector;
	RenderPassFrameStatus statuses;
	PassMapResourceInfos resources{};
	PassMapFrameGraph graph;
	UniqueTexture thumbnail;
	const PassResourcePreview& preview() const { return *preview_; }

	bool initialize(IRenderDevice& device, IPipelineStateManager& pipelines);
	static PassResourcePreview::Mode previewMode(EPassMapResource resource);
	static void readPreview(RenderGraphBuilder& builder, FrameGraph& targets, const PostprocessResult& postprocess, EPassMapResource preview);
	bool addTargetPreviews(FrameGraph& targets, GpuResourceManager& manager, const FrameContext& frame,
		const std::optional<LightingResult>& lighting, std::vector<IRenderer::TargetPreview>& previews);
	void releaseTargetPreviews(GpuResourceManager& manager);
	void record(const PassMapFrameInputs& frame, EPassMapResource preview, ITexture& output_target, ICommandList* commands);

private:
	std::unique_ptr<PassResourcePreview> preview_;
	std::array<UniqueTexture, kPassMapResourceCount> target_images_;
};

}  // namespace render
