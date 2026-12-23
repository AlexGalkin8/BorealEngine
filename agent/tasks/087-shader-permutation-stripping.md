# 087 — Shader permutation stripping for cooked builds

Status: planned. Priority: P1 for M6, after the variant registry in
[078](078-shader-permutations.md) and the first complete supported-variant
cook in [082](082-offline-shader-cooking.md). Use [086](086-pso-recorder.md)
captures as additional coverage evidence when available.

## Plan

1. Separate invalid/unsupported compile-time combinations from valid variants
   that can be omitted in a specific cooked package. Add explicit per-dimension
   retention policies to the registry for runtime-selectable features,
   material/asset-driven combinations and build-only settings. Follow Unity's
   distinction between keywords that must remain runtime-selectable and
   material features that can be narrowed from authored usage.
2. Enumerate possible variants for each supported target renderer and build
   configuration. Compute required combinations from project settings, cooked
   levels, referenced materials/assets, runtime feature switches, quality
   modes, optional SDK paths and hardware fallbacks. Include explicit required
   variants and dynamic runtime content declarations. For uncertain reachability,
   retain the variant and report why; capture absence alone is insufficient.
3. Integrate stripping into the existing cooker before compiling unused
   artifacts. Emit kept/stripped counts, reasons by permutation family,
   compile inputs, retained IDs and manifest validation. Keep development
   configurations able to compile supported variants and run an unstripped
   comparison cook with identical source and settings.
4. Validate the package and Recorder manifests against retained artifacts.
   Use explicit diagnostics on missing required variants, with build-time
   validation where possible. Preserve supported runtime toggles and hardware
   fallback behavior. Compare source-development and cooked output.

## Acceptance criteria

- In BorealShowcase and a generated project, cook the complete supported set
  and the stripped set. Report total candidates, invalid combinations, kept
  and stripped variants by reason, unique DXIL bytes, package size, clean and
  incremental cook time, and launch/shader-ready latency.
- Exercise all declared runtime configurations, material edits made before
  cooking, optional effects, quality modes and a supported fallback path on
  the target package. Verify visual parity and no missing expected shaders,
  including a valid but previously unrecorded runtime combination.
- Confirm an omitted build-only combination is rejected with a diagnostic,
  and a deliberately omitted required variant fails validation. Verify cooker
  determinism and invalidation when project settings, assets or shader source change.

## References

- [Unity — shader variant stripping](https://docs.unity3d.com/6000.0/Documentation/Manual/shader-variant-stripping.html) and [shader keywords](https://docs.unity3d.com/6000.0/Documentation/Manual/shader-keywords.html) for build-time filtering and runtime-selectable variants.
- [Unreal Engine — global shaders](https://dev.epicgames.com/documentation/en-us/unreal-engine/adding-global-shaders-to-unreal-engine) and [TShaderPermutationDomain](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/RenderCore/TShaderPermutationDomain) for compile rules and typed permutations.
- [Wicked Engine offline shader compiler](https://github.com/turanszkij/WickedEngine/blob/master/WickedEngine/offlineshadercompiler.cpp) for enumerating supported shader variants.
