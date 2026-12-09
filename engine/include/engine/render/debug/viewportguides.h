#pragma once

#include <engine/math/matrix.h>

#include <cstddef>
#include <optional>


struct ImDrawList;
struct ImVec2;

namespace scene {
class Scene;
}


namespace render {

bool projectViewportPosition(const math::Matrix4x4& view_projection, const math::Vector3& position,
	const ImVec2& minimum, const ImVec2& maximum, ImVec2& screen);
bool projectViewportSegment(const math::Matrix4x4& view_projection, const math::Vector3& start, const math::Vector3& end,
	const ImVec2& minimum, const ImVec2& maximum, ImVec2& screen_start, ImVec2& screen_end);

void drawPointLightGuides(ImDrawList& draw_list, const scene::Scene& scene, const math::Matrix4x4& view_projection,
	const ImVec2& minimum, const ImVec2& maximum, float scale, size_t selected_light_index, bool show_radius, bool show_positions = true);
std::optional<size_t> pickPointLightGuide(const scene::Scene& scene, const math::Matrix4x4& view_projection,
	const ImVec2& minimum, const ImVec2& maximum, float scale, size_t selected_light_index, const ImVec2& pointer);

}  // namespace render
