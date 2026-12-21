#pragma once

#include "passresourcepreview.hpp"

#include <engine/render/passmapresources.h>
#include <engine/render/renderpassstatus.h>


namespace render {

class ITexture;
struct PostprocessResult;
enum class ERenderOutput;
struct FrameContext;
struct GeometryFrame;
struct LightingResult;
struct PostprocessInputs;

// Borrowed until record() returns. Null outputs denote passes that produced no resource this frame.
struct PassMapFrameInputs
{
	const FrameContext& context;
	const GeometryFrame& geometry;
	const LightingResult& lighting;
	const PostprocessInputs& inputs;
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

	bool initialize(IRenderDevice& device, IPipelineStateManager& pipelines);
	void record(const PassMapFrameInputs& frame, EPassMapResource preview, ITexture& output_target, ERenderOutput output);

private:
	std::unique_ptr<PassResourcePreview> preview_;
};

}  // namespace render
