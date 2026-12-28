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

#include <algorithm>
#include <cmath>


namespace render {

namespace {

struct SelectionRect
{
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
};


SelectionRect selectionRect(const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection, uint32_t width, uint32_t height)
{
	const int32_t w = static_cast<int32_t>(width);
	const int32_t h = static_cast<int32_t>(height);
	const SelectionRect full{ 0, 0, w, h };
	SelectionRect rect{ w, h, 0, 0 };
	for (const auto& draw : draws)
	{
		const auto& center = draw.mesh.bounds_center;
		const auto& extent = draw.mesh.bounds_half_extents;
		for (uint32_t i = 0; i < 8; ++i)
		{
			const math::Vector4 corner{ center.x + ((i & 1) ? extent.x : -extent.x),
				center.y + ((i & 2) ? extent.y : -extent.y), center.z + ((i & 4) ? extent.z : -extent.z), 1.0f };
			const auto clip = view_projection * (draw.world * corner);
			// Projected corners alone cannot bound a box crossing the near plane.
			if (!(clip.z > 0.0f && clip.w > 0.0f)) return full;
			const float x = (clip.x / clip.w + 1.0f) * (0.5f * static_cast<float>(w));
			const float y = (1.0f - clip.y / clip.w) * (0.5f * static_cast<float>(h));
			if (!std::isfinite(x) || !std::isfinite(y)) return full;
			const int32_t u = static_cast<int32_t>(std::clamp(x, 0.0f, static_cast<float>(w)));
			const int32_t v = static_cast<int32_t>(std::clamp(y, 0.0f, static_cast<float>(h)));
			rect.left = std::min(rect.left, u);
			rect.top = std::min(rect.top, v);
			rect.right = std::max(rect.right, u + 1);
			rect.bottom = std::max(rect.bottom, v + 1);
		}
	}
	// Cover the two-pixel outline kernel and allow one extra pixel for projection rounding.
	constexpr int32_t kPadding = 3;
	return { std::max(0, rect.left - kPadding), std::max(0, rect.top - kPadding),
		std::min(w, rect.right + kPadding), std::min(h, rect.bottom + kPadding) };
}

}  // namespace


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
		inputs.editable_meshes = true;
		inputs.isolated_actor = viewport_->settings.isolated_actor;
		inputs.isolated_node = viewport_->settings.isolated_node;
		inputs.placement_preview = viewport_->settings.placement_preview;
	}
}


bool EditorRendering::addPickingPass(FrameRecording& recording, FrameGraph& targets, const StaticMeshDrawList& draws,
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
		drawEditorMeshes(commands, draws, camera.getViewProjectionMatrix(), picking_, lod_view, EEditorMeshPass::kPicking);

		recording.readback([this, &draws, &target, x = settings.pick_x, y = settings.pick_y]
		{
			const float id = device_.readFloatTexturePixel(target, x, y);
			if (id >= 1.0f && id <= static_cast<float>(draws.size()))
			{
				const StaticMeshDraw& draw = draws[static_cast<size_t>(id) - 1];
				viewport_->pick_actor = draw.actor_index;
				viewport_->pick_node = draw.node_index;
			}
		});
	})) return false;
	// Pixel readback happens after submission. Do not alias the ID target.
	return graph.markOutput(color);
}


bool EditorRendering::addSelectionPass(FrameGraph& targets, const StaticMeshDrawLists& draws, const scene::Camera& camera,
	const MeshLodView& lod_view)
{
	if (!viewport_ || viewport_->settings.debug_view != EDebugRenderView::kFinal || viewport_->settings.selected_actors.empty()) return true;
	const auto& indices = viewport_->settings.selected_actors;
	StaticMeshDrawList selected;
	for (const auto* list : { &draws.opaque, &draws.translucent })
	{
		for (const auto& draw : *list)
		{
			if (std::binary_search(indices.begin(), indices.end(), draw.actor_index)) selected.push_back(draw);
		}
	}
	if (selected.empty()) return true;
	if (!outline_)
	{
		auto mesh = makeStaticMeshPipelineDesc("editor/selection");
		mesh.output_merger_state.addRenderTarget(kBackBufferFormat);
		mesh.resource_layout_state[3] = RootParameter::makeConstants32Bits(2, 1, 0);
		if (!createMaskedDepthPipelines(pipelines_, mesh, selection_)) return false;
		GraphicsPipelineDesc desc = {};
		desc.shader_state.shader_name = "editor/outline";
		desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 3 } });
		desc.output_merger_state.addRenderTarget(kBackBufferFormat, EBlendMode::kAlphaRgb);
		desc.output_merger_state.depth_stencil.depth_enable = false;
		desc.output_merger_state.depth_stencil.depth_write = false;
		outline_ = pipelines_.createPipelineState(desc);
		if (!outline_) return false;
	}

	auto& graph = targets.graph;
	const auto size = graph.getTexture(targets.depth)->desc;
	const auto rect = selectionRect(selected, camera.getViewProjectionMatrix(), size.width, size.height);
	const auto depth = graph.createTexture("Selection depth", size, EGpuMemoryGroup::kUI);
	const auto mask = graph.createTexture("Selection color", { size.width, size.height, 1, 1, kBackBufferFormat, true },
		EGpuMemoryGroup::kUI);
	if (!graph.addPass("Editor selection", [&](RenderGraphBuilder& builder)
	{
		builder.write(depth, EResourceState::kDepthWrite);
		builder.write(mask, EResourceState::kRenderTarget);
	}, [this, &camera, &lod_view, depth, mask, selected = std::move(selected)](RenderGraphContext& context)
	{
		auto& commands = context.commands;
		auto& color = context.getTexture(mask);
		auto& z = context.getTexture(depth);
		commands.setRenderTarget(color, &z);
		commands.clearDepthStencil(z);
		commands.clearRenderTarget(color, 0.f, 0.f, 0.f, 0.f);
		commands.setFullscreenViewport(color);
		drawEditorMeshes(commands, selected, camera.getViewProjectionMatrix(), selection_, lod_view, EEditorMeshPass::kSelection);
	})) return false;
	return graph.addPass("Editor outline", [&](RenderGraphBuilder& builder)
	{
		builder.read(mask, EResourceState::kShaderResource);
		builder.read(depth, EResourceState::kShaderResource);
		builder.read(targets.depth, EResourceState::kShaderResource);
		builder.read(targets.output);
		builder.write(targets.output, EResourceState::kRenderTarget);
		builder.finish(targets.output, EResourceState::kShaderResource);
	}, [this, rect, mask, depth, scene_depth = targets.depth, output = targets.output](RenderGraphContext& context)
	{
		auto& commands = context.commands;
		auto& color = context.getTexture(output);
		commands.setRenderTarget(color);
		commands.setFullscreenViewport(color);
		commands.setScissorRect(rect.left, rect.top, rect.right, rect.bottom);
		commands.setPipelineState(*outline_);
		commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&context.getTexture(mask)),
			DescriptorResource::textureSRV(&context.getTexture(depth)), DescriptorResource::textureSRV(&context.getTexture(scene_depth)) });
		commands.draw(3, 0);
	});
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
