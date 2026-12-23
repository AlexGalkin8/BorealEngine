# 079 — Persistent shader bytecode and artifact cache

Status: planned. Priority: P1. Depends on [077](077-shader-source-paths.md)
and the first variant contract in [078](078-shader-permutations.md).

## Starting point

The [DXC wrapper](../../engine/source/render/source/interface/d3d12/d3d12shadercompiler.cpp)
compiles source to DXIL whenever a requested pipeline needs a shader.
The [pipeline manager](../../engine/source/render/source/pipelinestatemanager.cpp)
reuses identical PSOs within a process. A separate cache for reusable shader
artifacts across different PSOs and application launches is missing.

## Plan

1. Measure startup shader requests, duplicate compilations, DXC time and
   cacheable artifact sizes before adopting a persistent cache.
2. Cache immutable artifacts in memory by a deterministic compile-input key.
   Include logical source, entry point, stage/profile, normalized defines,
   actual arguments, build/debug options, compiler and validator identity,
   relevant cache/schema version and fingerprints of source and all resolved
   transitive includes. Track include-resolution changes, including a newly
   available higher-priority dependency. Keep the DXIL hash for artifact identity.
3. Add a versioned on-disk index and binary storage with validated sizes and
   hashes, atomic writes and coalesced identical requests. Revalidate
   dependency manifests before reusing artifacts. A corrupt, stale or missing
   cache entry triggers recompilation where source compilation is supported.
   Store generated cache files in a writable, configurable local cache directory.
4. Store DXIL and necessary reflection metadata, with optional PDB and
   diagnostic artifacts for development. Complete or share reflection export
   with [043](043-shader-profile-export.md). Invalidate the affected variants
   when Hot Reload observes changed input, keeping the last active pipeline
   until the replacement compiles and succeeds.
5. Provide hit/miss, unique shader counts, compile time, disk size and
   invalidation reasons, plus controls to bypass and clear only this cache.

## Acceptance criteria

- Two PSOs using the same shader input share one compilation. Restart
  with unchanged files and verify disk hits with matching DXIL and output.
- Edit one shader, a nested include and a permutation-specific include.
  Verify appropriate variants rebuild and unrelated artifacts remain valid.
  Change build options and compiler identity and verify a miss.
- Corrupt or remove an entry, relocate the project and retry. Verify
  successful recovery, deterministic logical keys and no stale artifact use.
- Report cold and warm startup and compile counts for BorealShowcase and
  Editor, including cache I/O overhead. Compare output with caching disabled.

## References

- [Unreal Engine shader development](https://dev.epicgames.com/documentation/en-us/unreal-engine/shader-development-in-unreal-engine) and [Derived Data Cache](https://dev.epicgames.com/documentation/unreal-engine/using-derived-data-cache-in-unreal-engine) for derived artifacts and compiler workflows.
- [Unity shader compilation](https://docs.unity3d.com/6000.0/Documentation/Manual/shader-compilation.html) for local shader caching and compiler-process workflows.
- [Wicked Engine shader compiler](https://github.com/turanszkij/WickedEngine/blob/master/WickedEngine/wiShaderCompiler.cpp) for compiled outputs and source dependency metadata.
