#ifndef BOREAL_LIGHTING_HLSLI
#define BOREAL_LIGHTING_HLSLI

#ifdef __cplusplus
#include "point_light.hlsli"

#include <engine/render/rendersettings.h>
#include <engine/scene/scene.h>

#include <array>
#include <cstddef>

namespace render {

using ShaderLightingModel = ELightingModel;
#else
#include "shared/point_light.hlsli"

typedef uint ShaderLightingModel;
#endif

static const ShaderUint kLightingDiffuse = 0;
static const ShaderUint kLightingBlinnPhong = 1;
static const ShaderUint kLightingPBR = 2;

static const ShaderUint kSpecularAntiAliasing = 1u;
static const ShaderUint kIsolateLighting = 2u;
static const ShaderUint kUnfilteredPointShadows = 4u;
static const ShaderUint kDiffuseSkyIrradiance = 16u;
static const ShaderUint kPointShadowStrengthShift = 8;

// Four one-based shadow slots per word. Zero means no shadow map.
static const ShaderUint kPointShadowSlotBits = 8;
static const ShaderUint kPointShadowSlotsPerWord = 32 / kPointShadowSlotBits;
static const ShaderUint kPointShadowSlotMask = (1u << kPointShadowSlotBits) - 1u;

inline ShaderUint pointShadowSlotShift(ShaderUint index)
{
    return (index % kPointShadowSlotsPerWord) * kPointShadowSlotBits;
}

inline ShaderUint unpackPointShadowSlot(ShaderUint slots, ShaderUint index)
{
    return (slots >> pointShadowSlotShift(index)) & kPointShadowSlotMask;
}

// HLSL cbuffer arrays have a 16-byte stride. Group four consecutive CPU values per vector.
#ifdef __cplusplus
constexpr uint32_t kPointShadowSlotWords = scene::kMaxPointLights / kPointShadowSlotsPerWord;
using PointShadowSlots = std::array<uint32_t, kPointShadowSlotWords>;
using PointShadowValues = std::array<float, scene::kMaxPointShadowMaps>;
#else
typedef uint4 PointShadowSlots[POINT_SHADOW_SLOT_VECTORS];
typedef float4 PointShadowValues[POINT_SHADOW_MAP_COUNT / 4];
#endif

struct DirectionalLightConstants
{
    ShaderFloat3 direction_to_light;
    ShaderLightingModel lighting_model;
    ShaderFloat3 light_gain;
    ShaderUint has_directional_light;
};

struct LightingConstants
{
    DirectionalLightConstants directional;
    ShaderMatrix inverse_view_projection;
    ShaderUint point_light_count;
    ShaderFloat3 camera_position;
    PointShadowValues point_shadow_near_planes;
    PointShadowSlots point_shadow_slots;
    float diffuse_ibl_intensity;
    ShaderUint specular_mip_count;
    ShaderUint flags;
    ShaderUint point_tile_columns;
    PointShadowValues point_shadow_source_radii;
};

#ifdef __cplusplus
static_assert(kLightingDiffuse == static_cast<uint32_t>(ELightingModel::kDiffuse));
static_assert(kLightingBlinnPhong == static_cast<uint32_t>(ELightingModel::kBlinnPhong));
static_assert(kLightingPBR == static_cast<uint32_t>(ELightingModel::kPBR));
static_assert(scene::kMaxPointShadowMaps <= kPointShadowSlotMask && scene::kMaxPointShadowMaps % 4 == 0);
static_assert(scene::kMaxPointLights % (4 * kPointShadowSlotsPerWord) == 0);
static_assert(sizeof(DirectionalLightConstants) == 32);
static_assert(offsetof(LightingConstants, inverse_view_projection) == 32);
static_assert(offsetof(LightingConstants, point_light_count) == 96);
static_assert(offsetof(LightingConstants, camera_position) == 100);
static_assert(offsetof(LightingConstants, point_shadow_near_planes) == 112);
static_assert(offsetof(LightingConstants, point_shadow_slots) == 112 + sizeof(PointShadowValues));
static_assert(offsetof(LightingConstants, diffuse_ibl_intensity) == 112 + sizeof(PointShadowValues) + sizeof(PointShadowSlots));
static_assert(offsetof(LightingConstants, point_shadow_source_radii) == offsetof(LightingConstants, diffuse_ibl_intensity) + 16);
static_assert(sizeof(LightingConstants) == 128 + 2 * sizeof(PointShadowValues) + sizeof(PointShadowSlots));

} // namespace render
#endif

#endif // BOREAL_LIGHTING_HLSLI
