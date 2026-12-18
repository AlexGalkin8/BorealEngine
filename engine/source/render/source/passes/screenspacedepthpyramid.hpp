#pragma once

#include "interface/common.h"

#include <memory>


namespace render {

class IRenderDevice;
class ITexture;
class IPipelineState;

class ScreenSpaceDepthPyramid final
{
public:
	static std::unique_ptr<ScreenSpaceDepthPyramid> create(IRenderDevice& device, bool farthest_depth = false);
	~ScreenSpaceDepthPyramid();
	const ITexture* execute(ITexture& depth, const char* name);
	void recordSubmission(FenceValue fence) { last_use_ = fence; }

private:
	ScreenSpaceDepthPyramid(IRenderDevice& device, IPipelineState& copy, IPipelineState& reduce, bool farthest_depth);

	IRenderDevice& device_;
	IPipelineState& copy_;
	IPipelineState& reduce_;
	ITexture* pyramid_ = nullptr;
	FenceValue last_use_ = 0;
	bool farthest_depth_ = false;
};

}  // namespace render
