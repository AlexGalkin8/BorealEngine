#ifndef BOREAL_MATERIAL_HLSLI
#define BOREAL_MATERIAL_HLSLI

#ifdef __cplusplus
#include "types.hlsli"

namespace render {
#else
#include "shared/types.hlsli"
#endif

static const ShaderUint kMetallicRoughnessTexture = 1;
static const ShaderUint kSpecularGlossinessTexture = 2;

#ifdef __cplusplus
enum class EMaterialTextureType : uint32_t
{
	kNone = 0,
	kMetallicRoughness = kMetallicRoughnessTexture,
	kSpecularGlossiness = kSpecularGlossinessTexture,
};
#else
typedef uint EMaterialTextureType;
#endif

// Bit 0 clamps only U on the base color map. V still wraps.
static const ShaderUint kMaterialFlagClampBaseColorU = 1u << 0;
// Bit 1 bypasses lighting for unlit materials.
static const ShaderUint kMaterialFlagUnlit = 1u << 1;
// Bit 2 selects the specular-glossiness workflow and makes the packed RGB factors valid.
static const ShaderUint kMaterialFlagSpecularGlossiness = 1u << 2;
// Bit 3 marks BC5 normal maps, whose positive Z is reconstructed from XY.
static const ShaderUint kMaterialFlagNormalXY = 1u << 3;
// The three 8-bit specular factors start at bits 8, 16 and 24 respectively.
static const ShaderUint kMaterialSpecularFactorShift = 8;

struct MaterialConstants
{
    ShaderFloat4 base_color_factor BOREAL_SHADER_DEFAULT({ 1.0f, 1.0f, 1.0f, 1.0f });
    ShaderFloat3 emissive_factor BOREAL_SHADER_DEFAULT({});
    float normal_scale BOREAL_SHADER_DEFAULT(0.0f);
    float roughness_factor BOREAL_SHADER_DEFAULT(1.0f);
    float metallic_factor BOREAL_SHADER_DEFAULT(1.0f);
    EMaterialTextureType material_texture_type BOREAL_SHADER_DEFAULT(EMaterialTextureType::kNone);
    float alpha_cutoff BOREAL_SHADER_DEFAULT(-1.0f);
    ShaderUint flags BOREAL_SHADER_DEFAULT(0);
    float occlusion_strength BOREAL_SHADER_DEFAULT(0.0f);
};

static const ShaderUint kMeshMaterialTextureCount = 5;
static const ShaderUint kBaseColorSlot = 0;
static const ShaderUint kNormalSlot = 1;
static const ShaderUint kMaterialSlot = 2;
static const ShaderUint kEmissiveSlot = 3;
static const ShaderUint kOcclusionSlot = 4;

struct GBufferDraw
{
    MaterialConstants material;
    ShaderUint first_visible_instance;
    ShaderUint textures[kMeshMaterialTextureCount];
};

struct TerrainCoverConstants
{
    MaterialConstants material;
    float uv_scale;
};

#ifdef __cplusplus
} // namespace render
#endif

#endif // BOREAL_MATERIAL_HLSLI
