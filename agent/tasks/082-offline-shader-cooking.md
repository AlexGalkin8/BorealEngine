# 082 — Offline shader compilation and Deploy packages

Status: planned. Priority: P1 for M6. Depends on [077](077-shader-source-paths.md),
[078](078-shader-permutations.md) and [079](079-shader-bytecode-cache.md).

## Starting point

[Deploy](037-deploy-build.md) stages shader sources and DXC runtime components.
The [compiler](../../engine/source/render/source/interface/d3d12/d3d12shadercompiler.cpp)
loads DXC in Deploy and compiles source at runtime. The target already excludes
Hot Reload. Some optional SDK pipelines supply compiled shader bytecode.

## Plan

1. Add an offline shader cooker sharing the compiler, variant registry,
   dependency resolver and artifact cache. Enumerate the selected renderer
   and supported feature/configuration variants. Produce a versioned
   manifest of logical variant IDs, target profiles, bytecode hashes and
   artifact locations, with incremental recompilation of changed inputs.
2. Integrate the cook with existing Visual Studio Deploy targets, level and
   project packaging and generated game templates. Keep one source of truth
   for runtime lookup and build-time variants. Validate all declared runtime
   paths, including optional features and SDK-provided bytecode. A missing
   required variant should fail cooking or produce an explicit runtime error.
3. Load cooked DXIL directly in Deploy, retaining runtime PSO creation on
   the target device. Reuse [080](080-pso-cache.md) when available, with a
   normal PSO creation path when the target-native cache is absent. Ship
   portable PSO descriptions or warm-up manifests separately from native
   adapter-specific cache blobs if precaching is needed.
4. Remove first-party HLSL and the runtime DXC dependency from the Deploy
   package once all supported first-party paths use cooked artifacts. Audit
   third-party dependencies separately. Keep source compilation and
   Hot Reload available in developer configurations, with optional cooked
   mode for parity checks.
5. Use the complete supported-variant cook as the comparison baseline for
   [087](087-shader-permutation-stripping.md). Include the portable Recorder
   manifest from [086](086-pso-recorder.md) when precaching is enabled and verify
   all references resolve to cooked artifacts.

## Acceptance criteria

- Build Deploy from Visual Studio and package one and multiple levels.
  Launch the result outside the source checkout without first-party HLSL
  or DXC when all dependencies permit it. Exercise each supported shader
  mode and report any optional runtime compiler dependency explicitly.
- Compare images and dispatch/draw behavior with the matching Release
  source-compiled shaders. Change one shared include and verify the
  incremental cook rebuilds dependent artifacts. Fail clearly on a missing
  variant or modified package artifact.
- Report clean versus incremental cook time, package size, time to first
  frame and runtime compiler invocation count. On a different adapter or
  unsupported native cache, create PSOs from the packaged bytecode.

## References

- [Wicked Engine offline shader compiler](https://github.com/turanszkij/WickedEngine/blob/master/WickedEngine/offlineshadercompiler.cpp)
- [Unreal Engine shader and PSO preparation](https://dev.epicgames.com/documentation/en-us/unreal-engine/optimizing-rendering-with-pso-caches-in-unreal-engine)
- [Unity shader compilation](https://docs.unity3d.com/6000.0/Documentation/Manual/shader-compilation.html) and [Godot shader baking and pipeline compilation](https://docs.godotengine.org/en/stable/tutorials/performance/pipeline_compilations.html).
