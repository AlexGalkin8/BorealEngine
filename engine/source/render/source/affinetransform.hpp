#pragma once

#include <engine/math/aabb.h>
#include <engine/math/matrix.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>


namespace render {

inline std::optional<math::Matrix4x4> invertAffineTransform(const math::Matrix4x4& world)
{
	using Vector3d = math::detail::Vector<double, 3>;
	const Vector3d column_x(world.at(0, 0), world.at(1, 0), world.at(2, 0));
	const Vector3d column_y(world.at(0, 1), world.at(1, 1), world.at(2, 1));
	const Vector3d column_z(world.at(0, 2), world.at(1, 2), world.at(2, 2));
	const Vector3d translation(world.at(0, 3), world.at(1, 3), world.at(2, 3));
	const std::array<Vector3d, 3> cofactors{ column_y.cross(column_z), column_z.cross(column_x), column_x.cross(column_y) };
	const double determinant = column_x.dot(cofactors[0]);
	if (determinant == 0.0 || !std::isfinite(determinant))
	{
		return std::nullopt;
	}

	math::Matrix4x4 world_to_local = math::Matrix4x4::identity();
	const double inverse_determinant = 1.0 / determinant;
	constexpr double kMaxFloat = std::numeric_limits<float>::max();
	for (uint32_t row = 0; row < 3; ++row)
	{
		const Vector3d axis = cofactors[row] * inverse_determinant;
		const std::array<double, 4> elements{ axis.x, axis.y, axis.z, -axis.dot(translation) };
		for (uint32_t column = 0; column < 4; ++column)
		{
			if (!(std::abs(elements[column]) <= kMaxFloat))
			{
				return std::nullopt;
			}
			world_to_local.at(row, column) = static_cast<float>(elements[column]);
		}
	}
	return world_to_local;
}


inline math::AABB transformBounds(const math::AABB& local, const math::Matrix4x4& world)
{
	// Contributions of each local axis give the extrema of the transformed box.
	math::AABB result;
	for (uint32_t row = 0; row < 3; ++row)
	{
		result.min[row] = world.at(row, 3);
		result.max[row] = world.at(row, 3);
		for (uint32_t column = 0; column < 3; ++column)
		{
			const float low = world.at(row, column) * local.min[column];
			const float high = world.at(row, column) * local.max[column];
			result.min[row] += std::min(low, high);
			result.max[row] += std::max(low, high);
		}
	}
	return result;
}

}  // namespace render
