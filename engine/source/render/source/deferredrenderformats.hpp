#pragma once

#include <engine/render/interface/common.h>


namespace render {

inline constexpr ETextureFormat kSceneDepthFormat = ETextureFormat::D32_Float;
inline constexpr ETextureFormat kGBufferBaseColorFormat = ETextureFormat::kRGBA8_Unorm_Srgb;
inline constexpr ETextureFormat kGBufferNormalFormat = ETextureFormat::kRGBA16_Float;
inline constexpr ETextureFormat kGBufferMaterialFormat = ETextureFormat::kRG8_Unorm;
inline constexpr ETextureFormat kGBufferGeometricNormalFormat = ETextureFormat::kRGBA16_Float;
inline constexpr ETextureFormat kGBufferSpecularFormat = ETextureFormat::kRGBA8_Unorm;
inline constexpr ETextureFormat kGBufferEmissiveFormat = ETextureFormat::kRGBA16_Float;
inline constexpr ETextureFormat kGBufferMotionFormat = ETextureFormat::kRG16_Float;
inline constexpr ETextureFormat kAmbientOcclusionFormat = ETextureFormat::kR32_Float;
inline constexpr ETextureFormat kDirectionalShadowMapFormat = ETextureFormat::D32_Float;
inline constexpr ETextureFormat kDirectionalShadowVisibilityFormat = ETextureFormat::kRG8_Unorm;
inline constexpr ETextureFormat kPointShadowMapFormat = ETextureFormat::D32_Float;
inline constexpr ETextureFormat kPointRsmReflectanceFormat = ETextureFormat::kRGBA8_Unorm_Srgb;
inline constexpr ETextureFormat kPointRsmNormalFormat = ETextureFormat::kRG16_Float;
inline constexpr ETextureFormat kPointRsmSampleFormat = ETextureFormat::kRGBA32_Float;
inline constexpr ETextureFormat kTaaHistoryDepthFormat = ETextureFormat::kR32_Float;
inline constexpr ETextureFormat kScreenSpaceReflectionHitFormat = ETextureFormat::kRGBA16_Float;
inline constexpr ETextureFormat kSceneLightingFormat = ETextureFormat::kRGBA16_Float;

}  // namespace render
