#pragma once

#include <interface/common.h>

#include "pipelinestatedesc.hpp"

#include <memory>


namespace render {

enum class EPipelineType
{
	kGraphics,
	kCompute,
	kMesh,
};


class IPipelineState : public internal::RenderObject
{
public:
	EPipelineType getType() const { return type_; }

	virtual ~IPipelineState();

protected:
	explicit IPipelineState(EPipelineType type);

private:
	EPipelineType type_;
};


class IGraphicsPipelineState : public IPipelineState
{
public:

public:
	virtual ~IGraphicsPipelineState() override;

protected:
	IGraphicsPipelineState(const GraphicsPipelineDesc& desc);

protected:
	GraphicsPipelineDesc desc_;
};


class IComputePipelineState : public IPipelineState
{
public:

public:
	virtual ~IComputePipelineState() override;

protected:
	IComputePipelineState(const ComputePipelineDesc& desc);

protected:
	ComputePipelineDesc desc_;
};


class IMeshPipelineState : public IPipelineState
{
public:
	virtual ~IMeshPipelineState() override;

protected:
	IMeshPipelineState(const MeshPipelineDesc& desc);

protected:
	MeshPipelineDesc desc_;
};

}  // namespace render
