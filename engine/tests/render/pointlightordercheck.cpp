#include "../../source/render/source/passes/lighting/pointlightorder.hpp"

#include <array>
#include <cstdio>
#include <limits>


int main()
{
	std::array<scene::PointLight, 7> lights;
	lights[0].position = { 8.0f, 0.0f, 0.0f };
	lights[1].position = { 2.0f, 0.0f, 0.0f };
	lights[2].position = { 0.0f, 0.0f, 0.0f };
	lights[2].enabled = false;
	lights[3].position = { 0.0f, 2.0f, 0.0f };
	lights[3].casts_shadows = false;
	lights[4].radius = 0.0f;
	lights[5].intensity = std::numeric_limits<float>::quiet_NaN();
	lights[6].position.x = std::numeric_limits<float>::infinity();

	std::vector<uint32_t> order;
	render::buildPointLightOrder(lights, {}, order);
	if (order != std::vector<uint32_t>{ 1, 3, 0 })
	{
		std::fputs("Point-light ordering, tie breaking or eligibility failed.\n", stderr);
		return 1;
	}

	render::buildPointLightOrder(lights, { 8.0f, 0.0f, 0.0f }, order);
	if (order != std::vector<uint32_t>{ 0, 1, 3 })
	{
		std::fputs("Point-light indices were not updated after camera motion.\n", stderr);
		return 2;
	}

	render::buildPointLightOrder({}, {}, order);
	if (!order.empty())
	{
		std::fputs("An empty scene retained stale point-light indices.\n", stderr);
		return 3;
	}
	std::puts("Point light order checks passed.");
	return 0;
}
