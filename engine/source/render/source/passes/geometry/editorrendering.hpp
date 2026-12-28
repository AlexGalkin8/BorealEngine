#pragma once

#include "interface/gpuresourcemanager.h"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/utility.h>
#include <engine/render/rendersettings.h>


namespace scene { class Camera; }


namespace render {

class IRenderDevice;
class ICommandList;
class IPipelineStateManager;
struct RenderSceneInputs;
struct FrameGraph;
class FrameRecording;


class EditorRendering final : public utility::NonCopyable
{
public:
	EditorRendering(IRenderDevice& device, IPipelineStateManager& pipelines);
	bool initialize();

	// Only renderViewport installs editor state. Regular frames never inherit a pick or an isolated actor.
	struct Viewport final : public utility::NonCopyable
	{
		Viewport(EditorRendering& editor, const ViewportRenderSettings& settings, EDebugRenderView& view);
		~Viewport();

		ViewportRenderSettings settings;
		size_t pick_actor = StaticMeshDraw::kNoActor;
		uint32_t pick_node = UINT32_MAX;
		bool reset_motion;
		bool reset_taa;

	private:
		EditorRendering& editor_;
		EDebugRenderView& view_;
		EDebugRenderView saved_view_;
	};

	void applySceneInputs(RenderSceneInputs& inputs) const;
	bool addPickingPass(FrameRecording& recording, FrameGraph& targets, const StaticMeshDrawList& draws, const scene::Camera& camera,
		const MeshLodView& lod_view);
	bool addSelectionPass(FrameGraph& targets, const StaticMeshDrawLists& draws, const scene::Camera& camera, const MeshLodView& lod_view);
	bool hasWorldGrid() const { return viewport_ && !grid_unavailable_ && viewport_->settings.world_grid_spacing > 0.0f; }
	void drawWorldGrid(ICommandList& commands, const scene::Camera& camera, ITexture& scene_color, ITexture& depth);

private:

	IRenderDevice& device_;
	IPipelineStateManager& pipelines_;
	StaticMeshPipelines picking_;
	StaticMeshPipelines selection_;
	IPipelineState* outline_ = nullptr;
	IPipelineState* grid_pipeline_ = nullptr;
	bool grid_unavailable_ = false;
	Viewport* viewport_ = nullptr;
	std::weak_ptr<scene::StaticMeshActor> previous_actor_;
	uint32_t previous_node_ = UINT32_MAX;
	bool previous_preview_ = false;
	EDebugRenderView previous_view_ = EDebugRenderView::kFinal;
	float previous_spacing_ = 0.0f;
};

}  // namespace render
