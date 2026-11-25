#include "pipelinestate.hpp"


namespace render {

IPipelineState::~IPipelineState()
{

}


IPipelineState::IPipelineState(EPipelineType type)
	: type_(type)
{

}

IGraphicsPipelineState::~IGraphicsPipelineState()
{
}


IGraphicsPipelineState::IGraphicsPipelineState(const GraphicsPipelineDesc& desc)
	: IPipelineState(EPipelineType::kGraphics)
	, desc_(desc)
{
}


IComputePipelineState::~IComputePipelineState()
{
}


IComputePipelineState::IComputePipelineState(const ComputePipelineDesc& desc)
	: IPipelineState(EPipelineType::kCompute)
	, desc_(desc)
{
}


IMeshPipelineState::~IMeshPipelineState()
{
}


IMeshPipelineState::IMeshPipelineState(const MeshPipelineDesc& desc)
	: IPipelineState(EPipelineType::kMesh)
{
}

}  // namespace render