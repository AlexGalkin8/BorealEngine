#pragma once

#include "interface/gpuresourcemanager.h"

#include <engine/math/vector.h>
#include <engine/render/renderer.h>

#include <array>
#include <cstdint>
#include <memory>


namespace render {
struct FrameGraph;
struct FrameContext;

class FrameTargetResize;
class ICommandList;
class IPipelineStateManager;
class IRenderDevice;


struct TaaInputs
{
	const ITexture& color;
	ITexture& depth;
	const ITexture& motion_vectors;
	math::Vector2 jitter_pixels;
	float near_plane;
	float far_plane;
};

struct TaaResolveInputs
{
	const TaaInputs& current;
	const ITexture& history_color;
	const ITexture& history_depth;
};

struct TaaConstants
{
	math::Vector2 current_jitter_uv;
	math::Vector2 jitter_delta_uv;
	uint32_t history_valid;
	float near_plane;
	float far_plane;
};

static_assert(sizeof(TaaConstants) == 7 * sizeof(uint32_t));


class ITaaPass
{
public:
	template<ETaaImplementation implementation>
	static std::unique_ptr<ITaaPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager) = delete;

	static std::unique_ptr<ITaaPass> create(
		IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager, ETaaImplementation implementation);

	virtual ~ITaaPass() = default;

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void invalidateHistory();
	math::Vector2 getJitterPixels() const;
	bool addTemporalPass(FrameGraph& targets, const FrameContext& frame, const ITexture*& output);

protected:
	ITaaPass(IRenderDevice& render_device, ETaaImplementation implementation);

	virtual void recordResolve(ICommandList& commands, ITexture& output_color, ITexture& output_depth,
		const TaaResolveInputs& inputs, const TaaConstants& constants) const = 0;

private:
	struct History
	{
		UniqueTexture color;
		UniqueTexture depth;
	};

	IRenderDevice& render_device_;
	const ETaaImplementation implementation_;
	std::array<History, 2> history_{};
	uint32_t write_index_ = 0;
	uint32_t jitter_index_ = 0;
	math::Vector2 previous_jitter_uv_{};
	bool history_valid_ = false;
};


template<>
std::unique_ptr<ITaaPass> ITaaPass::create<ETaaImplementation::kRaster>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

template<>
std::unique_ptr<ITaaPass> ITaaPass::create<ETaaImplementation::kCompute>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

}  // namespace render
