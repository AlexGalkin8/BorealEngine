#pragma once

#include <engine/render/raytracestats.h>

#include <array>


namespace render {

// Each leaf label identifies a dispatch independently of its surrounding render graph scopes.
inline constexpr std::array kRayTraceZones{
	"RT Sky primary", "RT GI primary", "RT GI bounce", "RT GI sky", "RT GI sun", "RT GI point",
	"RT Specular primary", "RT Specular bounce", "RT Specular sun", "RT Specular point"
};
static_assert(kRayTraceZones.size() == static_cast<uint32_t>(ERayTraceStage::kCount));


inline constexpr const char* rayTraceZone(ERayTraceStage stage, bool paired)
{
	if (paired)
	{
		switch (stage)
		{
		case ERayTraceStage::kDiffusePrimary: return "RT Sky + Specular primary";
		case ERayTraceStage::kGiPrimary: return "RT GI + Specular primary";
		case ERayTraceStage::kGiSun: return "RT GI + Specular sun";
		case ERayTraceStage::kGiPoint: return "RT GI + Specular point";
		default: break;
		}
	}
	return kRayTraceZones[static_cast<uint32_t>(stage)];
}

}  // namespace render
