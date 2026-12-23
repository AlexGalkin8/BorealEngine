# 078 — Shader registration and permutations

Status: planned. Priority: P1. Depends on [077](077-shader-source-paths.md).

## Starting point

[ShaderState](../../engine/source/render/source/interface/pipelinestatedesc.hpp)
stores one source name, a stage mask and a vector of arbitrary defines.
[The pipeline manager](../../engine/source/render/source/pipelinestatemanager.cpp)
chooses standard entry-point names, and DXC uses SM 6.6 stage profiles.
The G-buffer and software GI already contain real define-based variants.
Compute pipelines can also consume SDK-supplied bytecode, including NRD.

## Plan

1. Introduce a shader registration/request description with logical source,
   stage, explicit entry point, target profile, compile configuration and
   optional typed permutation dimensions. Support stage-specific sources,
   explicit profiles and precompiled shader artifacts. Keep SM 6.6 and
   existing entry names as migration defaults.
2. Use a deterministic variant ID and normalized define set. Support enums,
   bounded integers and booleans. Validate conflicting definitions and
   impossible combinations. Preserve vendor define compatibility. Separate
   shader variant identity from the later PSO descriptor and binary artifact ID.
3. Migrate a small G-buffer permutation family first, including the existing
   foliage and GPU G-buffer variants where compatible. Extend to one GI
   compute shader. Keep cheap runtime data and feature controls as shader
   parameters when appropriate. Measure variant count before expanding axes.
4. Expose the registered and requested variants with their settings, entry
   points and rejection reasons. Use the registry for cache keys,
   [043](043-shader-profile-export.md) and offline cooking.
   Check hardware capability before selecting newer profiles or stages.

## Acceptance criteria

- Repeated equivalent requests produce the same variant ID. Changing a
  define value, stage, entry point or profile produces a distinct request.
- Reject invalid combinations and conflicting defines with a readable
  message. Enumerate only the supported variants selected for the first
  migrated passes, and report their count.
- Verify the existing G-buffer and GI modes against the baseline images.
  Select a supported alternative profile in a fixture, and retain the
  SM 6.6 path when a higher profile is unavailable. Preserve NRD bytecode use.

## References

- [Unreal Engine TShaderPermutationDomain](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/RenderCore/TShaderPermutationDomain) and [global shaders](https://dev.epicgames.com/documentation/en-us/unreal-engine/adding-global-shaders-to-unreal-engine) for typed dimensions and compile rules.
- [Wicked Engine offline shader compiler](https://github.com/turanszkij/WickedEngine/blob/master/WickedEngine/offlineshadercompiler.cpp) for explicit supported combinations.
- [Unity shader variant stripping](https://docs.unity3d.com/6000.0/Documentation/Manual/shader-variant-stripping.html) informs the build rules in [087](087-shader-permutation-stripping.md).
