#ifndef BOREAL_POSTPROCESS_HLSLI
#define BOREAL_POSTPROCESS_HLSLI

#ifdef __cplusplus
#include "types.hlsli"
#include <engine/render/rendersettings.h>

namespace render {
#else
#include "shared/types.hlsli"
#include "shared/debug_views.hlsli"
#endif

static const ShaderUint kExposureBins = 64;
static const ShaderUint kExposureGroups = 256;

struct FxaaConstants
{
    int search_steps;
};

struct ExposureResolveConstants
{
    float delta_seconds;
    float brighten_rate;
    float darken_rate;
    ShaderUint has_previous_exposure;
};

struct TaaConstants
{
    ShaderVector2 current_jitter_uv;
    ShaderVector2 jitter_delta_uv;
    ShaderUint history_valid;
    float near_plane;
    float far_plane;
};

struct ToneMappingConstants
{
    float exposure;
    EDebugRenderView debug_view;
    ETaaDebugView taa_debug_view;
    ShaderUint auto_exposure_enabled;
    float near_plane;
    float far_plane;
};

#ifdef __cplusplus
} // namespace render
#endif

#endif // BOREAL_POSTPROCESS_HLSLI
