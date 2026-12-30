#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>


namespace render {

struct ShaderDefine
{
	std::wstring name;
	std::wstring value;

	bool operator==(const ShaderDefine&) const = default;
};

// ShaderMake and renderer factories must agree on the binding layout.
inline constexpr uint32_t kShaderPointShadowCount = 96;
inline constexpr uint32_t kShaderPointShadowVectors = 64;
inline constexpr uint32_t kShaderSkyRegister = 111;
inline constexpr uint32_t kShaderCascadeSize = 1024;
inline constexpr uint32_t kShaderReceiverGroup = 16;
inline constexpr uint32_t kShaderCullGroup = 64;
inline constexpr uint32_t kShaderGtaoQualities = 4;
inline constexpr uint32_t kShaderClosestRaysPerLane = 4;

enum class EGBufferVariant { kMesh, kFoliage, kInstances, kBatched };
enum class EAdaptiveKernel { kClassify, kMask, kReconstruct };

inline constexpr char kGBufferShader[] = "geometry/gbuffer";
inline constexpr char kAdaptiveShader[] = "lighting/indirect/adaptive_ray_sampling";

std::optional<std::vector<ShaderDefine>> gBufferDefines(EGBufferVariant variant);
std::optional<std::vector<ShaderDefine>> adaptiveDefines(EAdaptiveKernel kernel, bool specular = false, bool large_blocks = false);

// A stage variant is independent of raster state, resource bindings and source timestamps.
struct ShaderPermutation
{
	std::wstring source;
	std::wstring entry;
	std::wstring profile;
	std::vector<ShaderDefine> defines;

	uint64_t id() const;
	bool developmentOnly() const;
	bool operator==(const ShaderPermutation&) const = default;
};

std::span<const ShaderPermutation> registeredPermutations();
bool normalizeDefines(std::vector<ShaderDefine>& defines, std::wstring& error);
bool validatePermutation(const ShaderPermutation& request, std::wstring& error);

}  // namespace render
