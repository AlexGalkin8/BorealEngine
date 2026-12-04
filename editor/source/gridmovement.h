#pragma once

#include <engine/math/vector.h>

#include <cmath>


namespace editor {

enum class EGridMove
{
	kNone,
	kX,
	kY,
	kZ,
	kYZ,
	kZX,
	kXY,
	kScreen,
};

inline math::Vector3 snapGridPosition(const math::Vector3& current, const math::Vector3& requested, EGridMove move, float step)
{
	if (step <= 0.0f || move == EGridMove::kNone)
	{
		return requested;
	}

	const bool moves_x = move == EGridMove::kX || move == EGridMove::kZX || move == EGridMove::kXY || move == EGridMove::kScreen;
	const bool moves_y = move == EGridMove::kY || move == EGridMove::kYZ || move == EGridMove::kXY || move == EGridMove::kScreen;
	const bool moves_z = move == EGridMove::kZ || move == EGridMove::kYZ || move == EGridMove::kZX || move == EGridMove::kScreen;
	const auto snap = [step](float coordinate) { return static_cast<float>(std::round(static_cast<double>(coordinate) / step) * step); };
	return { moves_x ? snap(requested.x) : current.x, moves_y ? requested.y : current.y, moves_z ? snap(requested.z) : current.z };
}

}  // namespace editor
