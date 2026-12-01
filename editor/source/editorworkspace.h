#pragma once

#include <engine/viewporthost.h>
#include <engine/math/quaternion.h>

#include <memory>
#include <string>


namespace scene {
class StaticMeshActor;
}


namespace editor
{

class EditorWorkspace final : public engine::IViewportHost
{
public:
	void configureGui(float dpi_scale) override;
	Size beginViewport() override;
	bool drawViewport(const render::ITexture* texture, scene::Scene& scene, const scene::Camera& camera) override;

private:
	enum class EGizmoOperation
	{
		kMove,
		kRotate,
		kScale,
	};

private:
	void drawViewportToolbar();
	bool drawGizmo(scene::StaticMeshActor& actor, const scene::Camera& camera) const;
	std::shared_ptr<scene::StaticMeshActor> drawOutliner(scene::Scene& scene);
	void selectActor(const std::shared_ptr<scene::StaticMeshActor>& actor);
	void drawDetails(scene::StaticMeshActor& actor);

private:
	std::weak_ptr<scene::StaticMeshActor> selection_;
	std::string model_error_;
	math::Vector3 rotation_degrees_ = {};
	math::Quaternion displayed_rotation_;
	EGizmoOperation gizmo_operation_ = EGizmoOperation::kMove;
	float dpi_scale_ = 1.0f;
	float sidebar_width_ = 340.0f;
	Size viewport_size_;
	bool camera_active_ = false;
};

} // namespace editor
