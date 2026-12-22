#pragma once

#include "interface/gpuresourcemanager.h"


namespace render {

class IRenderDevice;
class IPipelineState;
struct LightingPaths;


struct ScreenSpaceDepth
{
	const ITexture* ssgi = nullptr;
	const ITexture* ssr = nullptr;
};


class DepthPyramids final
{
public:
	explicit DepthPyramids(IRenderDevice& device);
	~DepthPyramids();
	DepthPyramids(const DepthPyramids&) = delete;
	DepthPyramids& operator=(const DepthPyramids&) = delete;

	const ITexture* buildOcclusion(ITexture& depth);
	ScreenSpaceDepth buildScreenSpace(ITexture& depth, const LightingPaths& paths);
	void recordSubmission(FenceValue fence);

private:
	enum class Reduction { kNearest, kFarthest };

	struct Chain
	{
		Reduction reduction;
		IPipelineState* reduce = nullptr;
		UniqueTexture texture;
		FenceValue last_use = 0;
		bool initialized = false;
		bool pending = false;
	};

	void initialize(Chain& chain);
	void release(Chain& chain);
	const ITexture* build(Chain& chain, ITexture& depth, const char* name);

	IRenderDevice& device_;
	IPipelineState* copy_ = nullptr;
	Chain occlusion_{ Reduction::kFarthest };
	Chain screen_{ Reduction::kNearest };
};

}  // namespace render
