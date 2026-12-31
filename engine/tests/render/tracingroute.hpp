#pragma once

#include <array>


namespace render::test::tracing {

inline constexpr int kWarmup = 64;
inline constexpr int kMotion = 96;
inline constexpr int kSettle = 32;
inline constexpr int kStatic = 96;

inline constexpr int kTicksPerView = kWarmup + kMotion + kSettle + kStatic;
inline constexpr int kFramesPerSecond = 30;
inline constexpr char kTimingHeader[] = "view\ttick\tframe\ttype\tname\tms\tbegin_ms";


struct View
{
	const char* name;
	std::array<float, 3> eye;
	std::array<float, 3> direction;
	std::array<float, 3> up;
};

inline constexpr View kViews[] = {
	{ "Balcony", { 9.31132676f, 8.31322793f, -6.04067977f }, { 0.098424084f, -0.354215145f, 0.929970026f },
		{ -0.09396745f, 0.51267856f, 0.20521864f } },
	{ "Courtyard", { -8.8f, 1.72f, 0.85f }, { 1.f, 0.04f, -0.13f }, { 0.f, 1.f, 0.f } },
	{ "Arcade", { 6.3f, 1.66f, -4.8f }, { -1.f, -0.16f, 0.28f }, { 0.f, 1.f, 0.f } },
	{ "Columns", { -5.9f, 1.8f, 4.92f }, { 0.48f, -0.25f, -1.f }, { 0.f, 1.f, 0.f } }
};

}  // namespace render::test::tracing
