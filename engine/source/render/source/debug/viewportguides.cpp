#include <engine/render/debug/viewportguides.h>

#include <engine/math/math_utils.h>
#include <engine/scene/scene.h>

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>


namespace render {

namespace {

bool isInsideViewport(const ImVec2& position, const ImVec2& minimum, const ImVec2& maximum)
{
	return position.x >= minimum.x && position.x <= maximum.x && position.y >= minimum.y && position.y <= maximum.y;
}


bool projectLightMarker(const math::Matrix4x4& view_projection, const scene::PointLight& light,
	const ImVec2& minimum, const ImVec2& maximum, ImVec2& center)
{
	return projectViewportPosition(view_projection, light.position, minimum, maximum, center) && isInsideViewport(center, minimum, maximum);
}


float getLightMarkerRadius(bool selected, float scale)
{
	return (selected ? 6.0f : 4.0f) * scale;
}

}  // namespace


bool projectViewportPosition(const math::Matrix4x4& view_projection, const math::Vector3& position,
	const ImVec2& minimum, const ImVec2& maximum, ImVec2& screen)
{
	const math::Vector4 clip = view_projection * math::Vector4(position.x, position.y, position.z, 1.0f);
	if (!(clip.w > 0.0f && clip.z >= 0.0f && clip.z <= clip.w))
	{
		return false;
	}
	screen.x = minimum.x + (clip.x / clip.w * 0.5f + 0.5f) * (maximum.x - minimum.x);
	screen.y = minimum.y + (0.5f - clip.y / clip.w * 0.5f) * (maximum.y - minimum.y);
	return std::isfinite(screen.x) && std::isfinite(screen.y);
}


bool projectViewportSegment(const math::Matrix4x4& view_projection, const math::Vector3& start, const math::Vector3& end,
	const ImVec2& minimum, const ImVec2& maximum, ImVec2& screen_start, ImVec2& screen_end)
{
	const math::Vector4 a = view_projection * math::Vector4(start.x, start.y, start.z, 1.0f);
	const math::Vector4 b = view_projection * math::Vector4(end.x, end.y, end.z, 1.0f);
	const float distances_a[] = { a.w + a.x, a.w - a.x, a.w + a.y, a.w - a.y, a.z, a.w - a.z };
	const float distances_b[] = { b.w + b.x, b.w - b.x, b.w + b.y, b.w - b.y, b.z, b.w - b.z };
	float first = 0.0f;
	float last = 1.0f;

	// Clip in homogeneous space before dividing by W, including edges that cross the near plane.
	for (size_t plane = 0; plane < std::size(distances_a); ++plane)
	{
		const float d0 = distances_a[plane];
		const float d1 = distances_b[plane];
		if (d0 < 0.0f && d1 < 0.0f)
		{
			return false;
		}
		if (d0 < 0.0f)
		{
			first = std::max(first, d0 / (d0 - d1));
		}
		else if (d1 < 0.0f)
		{
			last = std::min(last, d0 / (d0 - d1));
		}
	}
	if (first > last)
	{
		return false;
	}
	const math::Vector4 clipped_start = a + (b - a) * first;
	const math::Vector4 clipped_end = a + (b - a) * last;
	if (!(clipped_start.w > 0.0f && clipped_end.w > 0.0f))
	{
		return false;
	}

	const auto to_screen = [&](const math::Vector4& clip)
	{
		return ImVec2(minimum.x + (clip.x / clip.w * 0.5f + 0.5f) * (maximum.x - minimum.x),
			minimum.y + (0.5f - clip.y / clip.w * 0.5f) * (maximum.y - minimum.y));
	};
	screen_start = to_screen(clipped_start);
	screen_end = to_screen(clipped_end);
	return std::isfinite(screen_start.x) && std::isfinite(screen_start.y) && std::isfinite(screen_end.x) && std::isfinite(screen_end.y);
}


void drawPointLightGuides(ImDrawList& draw_list, const scene::Scene& scene, const math::Matrix4x4& view_projection,
	const ImVec2& minimum, const ImVec2& maximum, float scale, size_t selected_light_index, bool show_radius, bool show_positions)
{
	draw_list.PushClipRect(minimum, maximum, true);
	const std::vector<scene::PointLight>& lights = scene.getPointLights();
	for (size_t index = 0; index < lights.size(); ++index)
	{
		const scene::PointLight& light = lights[index];
		const bool selected = selected_light_index == index;
		if (!show_positions && !selected)
		{
			continue;
		}
		const auto clamp_color = [](float channel) { return std::isfinite(channel) ? std::clamp(channel, 0.0f, 1.0f) : 0.0f; };
		const float opacity = light.enabled ? 1.0f : 0.45f;
		const ImU32 color = ImGui::ColorConvertFloat4ToU32(
			ImVec4(clamp_color(light.color.x), clamp_color(light.color.y), clamp_color(light.color.z), opacity));
		if (show_radius && selected && light.radius > 0.0f && std::isfinite(light.radius))
		{
			constexpr int kSegments = 48;
			constexpr std::array<math::Vector3, 3> kAxes = {{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } }};
			for (size_t plane = 0; plane < kAxes.size(); ++plane)
			{
				const math::Vector3& axis_x = kAxes[plane];
				const math::Vector3& axis_y = kAxes[(plane + 1) % kAxes.size()];
				math::Vector3 previous = light.position + axis_x * light.radius;
				for (int segment = 1; segment <= kSegments; ++segment)
				{
					const float angle = math::constants::kTwoPi * static_cast<float>(segment) / kSegments;
					const math::Vector3 offset = (axis_x * std::cos(angle) + axis_y * std::sin(angle)) * light.radius;
					const math::Vector3 current = light.position + offset;
					ImVec2 screen_start, screen_end;
					if (projectViewportSegment(view_projection, previous, current, minimum, maximum, screen_start, screen_end))
					{
						draw_list.AddLine(screen_start, screen_end, color, scale);
					}
					previous = current;
				}
			}
		}

		ImVec2 center;
		if (show_positions && projectLightMarker(view_projection, light, minimum, maximum, center))
		{
			const float marker_radius = getLightMarkerRadius(selected, scale);
			draw_list.AddCircleFilled(center, marker_radius + scale, IM_COL32(22, 22, 22, 225));
			draw_list.AddCircleFilled(center, marker_radius, color);
		}
	}
	draw_list.PopClipRect();
}


std::optional<size_t> pickPointLightGuide(const scene::Scene& scene, const math::Matrix4x4& view_projection,
	const ImVec2& minimum, const ImVec2& maximum, float scale, size_t selected_light_index, const ImVec2& pointer)
{
	if (!isInsideViewport(pointer, minimum, maximum))
	{
		return std::nullopt;
	}

	std::optional<size_t> hit;
	float closest_distance_squared = std::numeric_limits<float>::max();
	const std::vector<scene::PointLight>& lights = scene.getPointLights();
	for (size_t index = 0; index < lights.size(); ++index)
	{
		ImVec2 center;
		if (!projectLightMarker(view_projection, lights[index], minimum, maximum, center))
		{
			continue;
		}
		const float dx = pointer.x - center.x;
		const float dy = pointer.y - center.y;
		const float distance_squared = dx * dx + dy * dy;
		const float radius = getLightMarkerRadius(selected_light_index == index, scale) + scale;
		// With identical distances the marker drawn last is on top.
		if (distance_squared <= radius * radius && distance_squared <= closest_distance_squared)
		{
			closest_distance_squared = distance_squared;
			hit = index;
		}
	}
	return hit;
}

}  // namespace render
