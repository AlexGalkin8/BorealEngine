#include "rendergraph/framegraph.hpp"
#include "editorrendering.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "pipelinestatemanager.hpp"
#include "renderscene.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"

#include <engine/core/utility/assert.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>

#include <cmath>


namespace render {

EditorRendering::EditorRendering(IRenderDevice& device, IPipelineStateManager& pipelines)
	: device_(device)
	, pipelines_(pipelines)
{}


bool EditorRendering::initialize()
{
	GraphicsPipelineDesc picking_desc = makeStaticMeshPipelineDesc("geometry/depth_prepass");
	picking_desc.shader_state.addDefine(L"OBJECT_PICKING", L"1");
	picking_desc.output_merger_state.addRenderTarget(ETextureFormat::kR32_Float);
	picking_desc.output_merger_state.depth_stencil.depth_write = false;
	picking_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	picking_desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(2, 1, 0);
	return createMaskedDepthPipelines(pipelines_, picking_desc, picking_);
}


EditorRendering::Viewport::Viewport(EditorRendering& editor, const ViewportRenderSettings& requested, EDebugRenderView& view)
	: settings(requested)
	, editor_(editor)
	, view_(view)
	, saved_view_(view)
{
	if (!settings.isolated_actor)
	{
		settings.isolated_node = UINT32_MAX;
	}
	if (settings.debug_view != EDebugRenderView::kFinal || settings.isolated_actor)
	{
		settings.placement_preview.reset();
	}
	const bool preview = settings.placement_preview != nullptr;
	reset_motion = settings.isolated_actor != editor.previous_actor_.lock() || settings.isolated_node != editor.previous_node_ ||
		settings.debug_view != editor.previous_view_ || preview != editor.previous_preview_;

	float& spacing = settings.world_grid_spacing;
	if (!settings.show_world_grid || settings.debug_view != EDebugRenderView::kFinal)
	{
		spacing = 0.0f;
	}
	else if (!std::isfinite(spacing) || spacing <= 0.0f)
	{
		spacing = 1.0f;
	}
	reset_taa = spacing != editor.previous_spacing_;
	editor.previous_spacing_ = spacing;
	editor.previous_actor_ = settings.isolated_actor;
	editor.previous_node_ = settings.isolated_node;
	editor.previous_view_ = settings.debug_view;
	editor.previous_preview_ = preview;

	view_ = settings.debug_view;
	editor.viewport_ = this;
}


EditorRendering::Viewport::~Viewport()
{
	editor_.viewport_ = nullptr;
	view_ = saved_view_;
}


void EditorRendering::applySceneInputs(RenderSceneInputs& inputs) const
{
	if (viewport_)
	{
		inputs.isolated_actor = viewport_->settings.isolated_actor;
		inputs.isolated_node = viewport_->settings.isolated_node;
		inputs.placement_preview = viewport_->settings.placement_preview;
	}
}


bool EditorRendering::addPickingPass(FrameRecording& recording, FrameGraph& targets, const scene::Scene& scene, const StaticMeshDrawList& draws,
	const scene::Camera& camera, const MeshLodView& lod_view)
{
	if (!viewport_ || draws.empty()) return true;
	const auto& settings = viewport_->settings;
	auto& graph = targets.graph;
	const auto& size = graph.getTexture(targets.depth)->desc;
	if (settings.pick_x >= size.width || settings.pick_y >= size.height) return true;
	ASSERT_MSG_RETURN(draws.size() < (1u << 24), false, "Too many draws for exact float picking IDs");

	const auto color = graph.createTexture("ViewportObjectIDs", { size.width, size.height, 1, 1, ETextureFormat::kR32_Float, true },
		EGpuMemoryGroup::kUI);
	if (!graph.addPass("Viewport object IDs", [&](RenderGraphBuilder& builder)
	{
		builder.read(targets.depth, EResourceState::kDepthWrite);
		builder.write(color, EResourceState::kRenderTarget);
		builder.finish(color, EResourceState::kShaderResource);
	}, [&, this, color](RenderGraphContext& context)
	{
		auto& commands = context.commands;
		auto& target = context.getTexture(color);
		auto& depth = context.getTexture(targets.depth);
		commands.setRenderTarget(target, &depth);
		commands.clearRenderTarget(target, 0.0f, 0.0f, 0.0f, 0.0f);
		commands.setFullscreenViewport(target);
		const int32_t x = static_cast<int32_t>(settings.pick_x);
		const int32_t y = static_cast<int32_t>(settings.pick_y);
		commands.setScissorRect(x, y, x + 1, y + 1);
		drawStaticMeshIds(commands, draws, camera.getViewProjectionMatrix(), picking_, lod_view);

		recording.readback([this, &scene, &draws, &target, x = settings.pick_x, y = settings.pick_y]
		{
			const float id = device_.readFloatTexturePixel(target, x, y);
			if (id >= 1.0f && id <= static_cast<float>(draws.size()))
			{
				const StaticMeshDraw& draw = draws[static_cast<size_t>(id) - 1];
				if (draw.actor_index < scene.getStaticMeshActors().size())
				{
					viewport_->pick = { scene.getStaticMeshActors()[draw.actor_index], draw.node_index };
				}
			}
		});
	})) return false;
	// Pixel readback happens after submission. Do not alias the ID target.
	return graph.markOutput(color);
}


void EditorRendering::drawWorldGrid(ICommandList& commands, const scene::Camera& camera, ITexture& scene_color, ITexture& depth)
{
	const float spacing = viewport_->settings.world_grid_spacing;

	struct GridConstants
	{
		math::Matrix4x4 view_projection;
		math::Vector3 camera_position;
		float spacing;
	};
	static_assert(sizeof(GridConstants) == 20 * sizeof(uint32_t));
	constexpr uint32_t kConstantCount = sizeof(GridConstants) / sizeof(uint32_t);
	if (!grid_pipeline_)
	{
		GraphicsPipelineDesc desc = {};
		desc.shader_state.shader_name = "editor/editor_grid";
		desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, kConstantCount);
		desc.output_merger_state.addRenderTarget(kSceneLightingFormat, EBlendMode::kAlpha);
		desc.output_merger_state.depth_stencil.format = kSceneDepthFormat;
		desc.output_merger_state.depth_stencil.depth_write = false;
		desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kLessEqual;
		grid_pipeline_ = pipelines_.createPipelineState(desc);
		if (!grid_pipeline_)
		{
			grid_unavailable_ = true;
			return;
		}
	}

	const GridConstants constants = { camera.getViewProjectionMatrix(), camera.getPosition(), spacing };
	commands.setRenderTarget(scene_color, &depth);
	commands.setFullscreenViewport(scene_color);
	commands.setPipelineState(*grid_pipeline_);
	commands.setGraphicsRoot32BitConstants(0, kConstantCount, &constants);
	commands.draw(6, 0);
}


}  // namespace render
