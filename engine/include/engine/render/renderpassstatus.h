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
	kPointRsm,
	kSoftwareGi,
	kSky,
	kSsr,
	kFog,
	kForwardTranslucency,
	kPostprocess,
	kTaa,
	kExposure,
	kMotionBlur,
	kDepthOfField,
	kBloom,
	kLensFlare,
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
	kUsingPointRsm,
	kUsingSoftwareGi,
	kNoCaptures,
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
	kFogDisabled,
	kNoTranslucency,
	kUnimplemented,
};

inline constexpr size_t kRenderPassCount = static_cast<size_t>(ERenderPass::kCount);

enum class EGlobalIlluminationMethod : uint8_t
{
	kNone,
	kSsgi,
	kRsm,
	kSsgiWithRsm,
	kSoftwareProbes,
	kSoftwarePixels,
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
	EAmbientOcclusion ao_method{};
	bool ao_nrd_active = false;
};

}  // namespace render
