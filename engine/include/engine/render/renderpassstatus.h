#pragma once

#include <array>
#include <cstddef>
#include <cstdint>


namespace render {

enum class ERenderPass : uint8_t
{
	kGpuMeshCulling,
	kGpuSorting,
	kDepthPrepass,
	kGBuffer,
	kDirectionalShadows,
	kPointShadows,
	kSsao,
	kPointLightCulling,
	kDeferredLighting,
	kGlobalIllumination,
	kSsgi,
	kSoftwareGi,
	kSky,
	kSsr,
	kSoftwareSpecular,
	kReflectionComposite,
	kForwardTranslucency,
	kPostprocess,
	kTaa,
	kExposure,
	kToneMapping,
	kFxaa,
	kCount,
};

enum class ERenderPassStatus : uint8_t
{
	kPending,
	kDisabled,
	kScheduled,
	kDebugOutput,
	kManualExposure,
	kDebugView,
	kTaaDebugView,
	kNeedsDeferredInputs,
	kNeedsDeferredLighting,
	kNeedsGBuffer,
	kNeedsGpuCulling,
	kNeedsPostprocess,
	kNeedsToneMapping,
	kNeedsPbr,
	kNeedsPointShadows,
	kNeedsSpecularBrdf,
	kUsingFxaa,
	kUsingSoftwareGi,
	kPreparationFailed,
	kNoConsumers,
	kNoInstances,
	kNoActiveLight,
	kNoShadowLights,
	kShadowBudgetZero,
	kShadowStrengthZero,
	kTooFewLights,
	kNothingToSort,
	kGpuFallback,
	kNoEnvironment,
	kNoReflectionInputs,
	kNoTranslucency,
	kUsingTracedSky,
};

inline constexpr size_t kRenderPassCount = static_cast<size_t>(ERenderPass::kCount);

enum class EGlobalIlluminationMethod : uint8_t
{
	kNone,
	kSsgi,
	kSoftwarePixels,
	kSsgiWithSoftwareGi,
};

enum class EReflectionMethod : uint8_t
{
	kNone,
	kSsr,
	kSoftware,
	kHybrid,
	kSeparate,
};

constexpr EReflectionMethod getReflectionMethod(bool ssr, bool software, bool reuse_hits)
{
	using enum EReflectionMethod;
	if (ssr && software) return reuse_hits ? kHybrid : kSeparate;
	if (ssr) return kSsr;
	return software ? kSoftware : kNone;
}

enum class ERayPairingState : uint8_t
{
	kOff,
	kPaired,
	kMissingDiffuse,
	kMissingSpecular,
	kNotRecorded,
	kMissingPrimary,
	kSkyOnly,
	kReprojection,
	kHitCache,
	kNoShadowSource,
	kSunCsm,
};


struct RayPairingStatus
{
	ERayPairingState primary = ERayPairingState::kOff;
	ERayPairingState sun = ERayPairingState::kOff;
	ERayPairingState point = ERayPairingState::kOff;
};

enum class EAmbientOcclusion;

struct RenderPassFrameStatus
{
	ERenderPassStatus get(ERenderPass pass) const { return statuses[static_cast<size_t>(pass)]; }

	void set(ERenderPass pass, ERenderPassStatus state)
	{
		statuses[static_cast<size_t>(pass)] = state;
	}

	void set(ERenderPass pass, bool enabled, ERenderPassStatus state = ERenderPassStatus::kScheduled)
	{
		set(pass, enabled ? state : ERenderPassStatus::kDisabled);
	}

	std::array<ERenderPassStatus, kRenderPassCount> statuses{};
	EGlobalIlluminationMethod gi_method = EGlobalIlluminationMethod::kNone;
	EReflectionMethod reflection_method = EReflectionMethod::kNone;
	RayPairingStatus ray_pairing{};
	EAmbientOcclusion ao_method{};
	bool ao_nrd_active = false;
};

}  // namespace render
