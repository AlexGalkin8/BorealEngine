#pragma once

#include <engine/math/matrix.h>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>


namespace asset {

struct ModelNode
{
	static constexpr uint32_t kNoParent = std::numeric_limits<uint32_t>::max();

	std::string name;
	math::Matrix4x4 local_transform = math::Matrix4x4::identity();
	uint32_t parent_index = kNoParent;
	std::vector<uint32_t> children;
	std::vector<uint32_t> mesh_indices;
};

} // namespace asset
