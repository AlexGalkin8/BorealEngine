#pragma once

#include <engine/render/interface/common.h>


namespace render {

inline constexpr ETextureFormat kSceneDepthFormat = ETextureFormat::D32_Float;
inline constexpr ETextureFormat kGBufferBaseColorFormat = ETextureFormat::kRGBA8_Unorm_Srgb;
inline constexpr ETextureFormat kGBufferNormalFormat = ETextureFormat::kRGBA16_Float;
inline constexpr ETextureFormat kGBufferMaterialFormat = ETextureFormat::kRG8_Unorm;
inline constexpr ETextureFormat kAmbientOcclusionFormat = ETextureFormat::kRG8_Unorm;
inline constexpr ETextureFormat kComputeAmbientOcclusionFormat = ETextureFormat::kR32_Float;
inline constexpr ETextureFormat kDirectionalShadowMapFormat = ETextureFormat::D32_Float;
inline constexpr ETextureFormat kDirectionalShadowVisibilityFormat = ETextureFormat::kRG8_Unorm;
inline constexpr ETextureFormat kSceneLightingFormat = ETextureFormat::kRGBA16_Float;

}  // namespace render
