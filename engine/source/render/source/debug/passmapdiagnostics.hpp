#pragma once

#include "passresourcepreview.hpp"
#include "interface/gpuresourcemanager.h"

#include <engine/render/passmapresources.h>
#include <engine/render/renderpassstatus.h>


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

struct PassMapDiagnostics
{
	RenderPassFrameStatus statuses;
	PassMapResourceInfos resources{};
	PassMapFrameGraph graph;
	UniqueTexture thumbnail;
	const PassResourcePreview& preview() const { return *preview_; }

	bool initialize(IRenderDevice& device, IPipelineStateManager& pipelines);
	static void readPreview(RenderGraphBuilder& builder, FrameGraph& targets, const PostprocessResult& postprocess, EPassMapResource preview);
	void record(const PassMapFrameInputs& frame, EPassMapResource preview, ITexture& output_target, ICommandList* commands);

private:
	std::unique_ptr<PassResourcePreview> preview_;
};

}  // namespace render
