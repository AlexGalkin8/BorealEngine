#include "../debugmenu.h"
#include "widgets.hpp"
#include <imgui_internal.h>
#include <engine/render/debug/viewportguides.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>
#include <algorithm>


namespace engine {

static void prepareLightWindow(float height)
{
	const ImGuiViewport& viewport = *ImGui::GetMainViewport();
	const float scale = ImGui::GetIO().FontGlobalScale;
	ImGui::SetNextWindowPos(viewport.GetWorkCenter(), ImGuiCond_FirstUseEver, { .5f, .5f });
	ImGui::SetNextWindowSize({ 490.f * scale, height * scale }, ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSizeConstraints({}, viewport.WorkSize);
}


static void drawPointLights(scene::Scene& scene, bool& is_open, bool& pinned, bool& show_positions, bool& show_radius, int& guide_light_number)
{
	prepareLightWindow(460.f);
	if (beginPinnableWindow("Point lights", is_open, pinned))
	{
		auto lights = scene.getPointLights();
		if (ImGui::Checkbox("Show positions", &show_positions)) ImGui::MarkIniSettingsDirty();
		ImGui::SetItemTooltip("Show light positions. Left-click a marker in the viewport to toggle its light.");
		ImGui::SameLine();
		if (ImGui::Checkbox("Show radius", &show_radius)) ImGui::MarkIniSettingsDirty();
		ImGui::SetItemTooltip("Show the radius of the selected point light.");
		const int max_light_number = std::max(1, static_cast<int>(lights.size()));
		guide_light_number = std::clamp(guide_light_number, 1, max_light_number);
		if (show_radius && !lights.empty())
		{
			if (ImGui::SliderInt("Radius for point light", &guide_light_number, 1, max_light_number, "#%d", ImGuiSliderFlags_AlwaysClamp))
				ImGui::MarkIniSettingsDirty();
		}
		for (size_t index = 0; index < lights.size(); ++index)
		{
			ImGui::PushID(static_cast<int>(index));
			ImGui::SeparatorText(("Point light " + std::to_string(index + 1)).c_str());
			scene::PointLight& light = lights[index];
			const auto before = light;
			ImGui::Checkbox("Enabled", &light.enabled);
			ImGui::Checkbox("Cast shadows", &light.casts_shadows);
			float position[] = { light.position.x, light.position.y, light.position.z };
			if (ImGui::DragFloat3("Position", position, 0.05f))
			{
				light.position = { position[0], position[1], position[2] };
			}
			float color[] = { light.color.x, light.color.y, light.color.z };
			if (ImGui::ColorEdit3("Color", color, ImGuiColorEditFlags_Float))
			{
				light.color = { color[0], color[1], color[2] };
			}
			ImGui::DragFloat("Intensity", &light.intensity, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::DragFloat("Radius", &light.radius, 0.05f, 0.01f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			if (light.casts_shadows)
			{
				ImGui::DragFloat("Source Radius (m)", &light.source_radius, 0.01f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
				ImGui::SetItemTooltip("Emitter radius for PCSS, limited by the light radius. Zero uses PCF.");
			}
			if (before.enabled != light.enabled || before.casts_shadows != light.casts_shadows || before.position != light.position ||
				before.color != light.color || before.intensity != light.intensity || before.radius != light.radius ||
				before.source_radius != light.source_radius)
				scene.updateLight(light);
			const bool remove = ImGui::Button("Remove");
			ImGui::PopID();
			if (remove)
			{
				scene.removeLight(light.identity);
				if (guide_light_number > static_cast<int>(index + 1))
				{
					--guide_light_number;
				}
				break;
			}
		}

		ImGui::BeginDisabled(lights.size() >= scene::kMaxPointLights);
		if (ImGui::Button("Add point light"))
		{
			scene.insertLight(scene::PointLight{});
		}
		ImGui::EndDisabled();
	}
	ImGui::End();
}


void DebugMenu::drawLightControls(scene::Scene& scene)
{
	if (directional_light_.isVisible(visible_))
	{
		prepareLightWindow(245.f);
		if (beginPinnableWindow("Directional light", directional_light_.open, directional_light_.pinned))
		{
			scene::DirectionalLight& light = scene.getDirectionalLight();
			ImGui::Checkbox("Enabled", &light.enabled);
			float direction[] = { light.direction_to_light.x, light.direction_to_light.y, light.direction_to_light.z };
			if (ImGui::SliderFloat3("Direction to light", direction, -1.0f, 1.0f))
			{
				light.direction_to_light = { direction[0], direction[1], direction[2] };
			}

			float color[] = { light.color.x, light.color.y, light.color.z };
			if (ImGui::ColorEdit3("Color", color, ImGuiColorEditFlags_Float))
			{
				light.color = { color[0], color[1], color[2] };
			}
			ImGui::Checkbox("Use lux", &light.use_lux);
			ImGui::DragFloat(light.use_lux ? "Illuminance (lx)" : "Intensity", &light.intensity, light.use_lux ? 1.0f : 0.05f);
			if (light.intensity < 0.0f)
			{
				light.intensity = 0.0f;
			}
		}
		ImGui::End();
		directional_light_.pinned &= directional_light_.open;
	}
	if (point_lights_.isVisible(visible_))
	{
		drawPointLights(scene, point_lights_.open, point_lights_.pinned,
			show_point_light_positions_, show_point_light_radius_, point_light_guide_number_);
		point_lights_.pinned &= point_lights_.open;
	}
}


void DebugMenu::handleLightGuideClick(scene::Scene& scene)
{
	if (!show_point_light_positions_ || ImGui::GetIO().WantCaptureMouse ||
		!ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseDown(ImGuiMouseButton_Right))
	{
		return;
	}

	auto lights = scene.getPointLights();
	if (lights.empty()) return;
	const ImGuiViewport& viewport = *ImGui::GetMainViewport();
	const ImVec2 maximum(viewport.Pos.x + viewport.Size.x, viewport.Pos.y + viewport.Size.y);
	const size_t selected = std::min(static_cast<size_t>(point_light_guide_number_), lights.size()) - 1;
	const auto hit = render::pickPointLightGuide(scene, scene.getCamera().getViewProjectionMatrix(),
		viewport.Pos, maximum, 1.0f, selected, ImGui::GetMousePos());
	if (hit)
	{
		lights[*hit].enabled = !lights[*hit].enabled;
		scene.updateLight(lights[*hit]);
		point_light_guide_number_ = static_cast<int>(*hit + 1);
	}
}


void DebugMenu::drawLightGuides(const scene::Scene& scene) const
{
	if ((!show_point_light_positions_ && !show_point_light_radius_) || scene.getPointLights().empty())
	{
		return;
	}

	const ImGuiViewport& viewport = *ImGui::GetMainViewport();
	const ImVec2 maximum(viewport.Pos.x + viewport.Size.x, viewport.Pos.y + viewport.Size.y);
	const size_t selected = std::min(static_cast<size_t>(point_light_guide_number_), scene.getPointLights().size()) - 1;
	render::drawPointLightGuides(*ImGui::GetBackgroundDrawList(), scene, scene.getCamera().getViewProjectionMatrix(),
		viewport.Pos, maximum, 1.0f, selected, show_point_light_radius_, show_point_light_positions_);
}

}  // namespace engine
