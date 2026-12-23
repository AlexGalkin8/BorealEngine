# 086 — PSO Recorder and loading-time replay

Status: planned. Priority: P1. Depends on [078](078-shader-permutations.md),
[079](079-shader-bytecode-cache.md) and the initial key audit and diagnostics
in [080](080-pso-cache.md). The initial replay is an input to 080's cache
comparison; it can run with driver-managed caching alone.

## Plan

1. Collect deduplicated graphics and compute PSO requests at the pipeline
   manager and actual binds/draws/dispatches at command recording. Distinguish
   requested, used and precached-but-unused pipelines, with counts, scene,
   pass, feature settings and first-use location. Handle concurrent requests.
2. Serialize versioned portable descriptions using canonical effective state
   from 080, stable variant and root-layout IDs, actual artifact hashes,
   vertex layout, render/depth formats, sample count and fixed-function state.
   Preserve graphics and compute distinctions. Revalidate against the current
   shader registry and renderer configuration before replay; resolve stable
   IDs to current compatible artifacts and reject unsupported/stale entries
   with diagnostics. Store target-native cache blobs separately.
3. Capture deterministic camera paths in Cornell Box, Intel Sponza, Village
   and BorealTerrain, including representative effect toggles, terrain, GUI
   and optional supported features. Merge traces with explicit required PSOs
   from renderer and project settings. Record build, target configuration,
   selected modes and observed coverage. Permit inspection and export of the list.
4. Replay a bounded list at startup or relevant level loading through ordinary
   PSO creation, using the same cache and resource ownership as normal rendering.
   On an unrecorded valid request, create the normal PSO and capture the miss.
   Report prewarmed/used/unused, misses, late requests and creation cost.
   Feed the same list to both driver-only and explicit-cache modes of 080.
   Extend to asynchronous scheduling and prediction in [081](081-shader-compilation-scheduling.md).
5. Optionally package the portable manifest with [082](082-offline-shader-cooking.md)
   and use it as additional evidence in [087](087-shader-permutation-stripping.md).

## Acceptance criteria

- Capture two overlapping scene runs and merge them deterministically without
  duplicate PSO descriptions. Verify different root layouts, render formats and
  shader variants produce distinct records, including concurrent requests.
- Replay in a fresh process, including a warm driver-cache condition, and
  compare loading time, first-use hitches and requested/used/unused/missed PSOs
  against on-demand creation on a held-out camera path. Preserve output with
  unrecorded optional features and diagnose stale records after Hot Reload.
- Validate malformed or incompatible records and explicit required pipelines.
  Report list size, creation time, coverage, memory and missed warm-ups; confirm
  the same replay manifest can drive all four modes of 080.

## References

- [Unreal Engine — manually creating bundled PSO caches](https://dev.epicgames.com/documentation/en-us/unreal-engine/manually-creating-bundled-pso-caches-in-unreal-engine) for recorded and stable PSO identities.
- [Unity — experimental GraphicsStateCollection](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/Experimental.Rendering.GraphicsStateCollection.html) for variant/state capture and warm-up.
- [Nixxes — Marvel's Spider-Man Remastered PC postmortem (GDC 2023)](https://gdcvault.com/play/1028914/Advanced-Graphics-Summit-Marvel-s) for production D3D12 pipeline-state management and loading-time preparation.
