#pragma once

#include "interface/gpuresourcemanager.h"


namespace render {

class IRenderDevice;
class IPipelineState;
struct LightingPaths;


struct FrameGraph;


class DepthPyramids final
{
public:
	explicit DepthPyramids(IRenderDevice& device);
	DepthPyramids(const DepthPyramids&) = delete;
	DepthPyramids& operator=(const DepthPyramids&) = delete;

	bool addOcclusion(FrameGraph& targets);
	bool addScreenSpace(FrameGraph& targets, const LightingPaths& paths);

private:
	enum class Reduction { kNearest, kFarthest };

	struct Chain
	{
		Reduction reduction;
		IPipelineState* reduce = nullptr;
		bool initialized = false;
	};

	void initialize(Chain& chain);
	bool addPass(FrameGraph& targets, Chain& chain, const char* name);

	IRenderDevice& device_;
	IPipelineState* copy_ = nullptr;
	Chain occlusion_{ Reduction::kFarthest };
	Chain screen_{ Reduction::kNearest };
};

}  // namespace render
