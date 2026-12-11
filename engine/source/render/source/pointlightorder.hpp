#pragma once

#include <engine/scene/scene.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>


namespace render {

inline bool isPointLightActive(const scene::PointLight& light)
{
	return light.enabled && light.radius > 0.0f && light.intensity > 0.0f &&
		std::isfinite(light.radius) && std::isfinite(light.intensity) &&
		std::isfinite(light.position.x) && std::isfinite(light.position.y) && std::isfinite(light.position.z);
}

inline void buildPointLightOrder(std::span<const scene::PointLight> lights, const math::Vector3& eye, std::vector<uint32_t>& order,
	bool shadows_only = false)
{
	order.clear();
	const uint32_t count = static_cast<uint32_t>(std::min<size_t>(lights.size(), scene::kMaxPointLights));
	order.reserve(count);
	std::array<double, scene::kMaxPointLights> distances;
	for (uint32_t index = 0; index < count; ++index)
	{
		const scene::PointLight& light = lights[index];
		if (!isPointLightActive(light) || (shadows_only && !light.casts_shadows))
		{
			continue;
		}
		const double x = static_cast<double>(light.position.x) - eye.x;
		const double y = static_cast<double>(light.position.y) - eye.y;
		const double z = static_cast<double>(light.position.z) - eye.z;
		const double distance = x * x + y * y + z * z;
		if (std::isfinite(distance))
		{
			distances[index] = distance;
			order.push_back(index);
		}
	}

	std::sort(order.begin(), order.end(), [&distances](uint32_t a, uint32_t b)
	{
		return distances[a] == distances[b] ? a < b : distances[a] < distances[b];
	});
}

}  // namespace render
