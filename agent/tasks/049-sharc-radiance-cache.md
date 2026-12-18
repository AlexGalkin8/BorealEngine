# 049 — Prototype SHaRC in DeferredRenderer

Status: planned. Depends on a validated ReSTIR GI baseline from
[task 040](040-cornell-gi-comparison.md#restir-gi-plan).

## Scope

Evaluate NVIDIA's spatial hash radiance cache for multi-bounce indirect
lighting in the existing DeferredRenderer. Reuse the validated tracing and
hit-shading path. Start with diffuse secondary surfaces and consider glossy
reflections only after the diffuse experiment.

## Plan

1. Pin the RTXGI SDK revision, review its license and shader requirements,
   and verify support on the target RTX. Record the current ReSTIR GI
   one-bounce baseline. Establish a comparable uncached multi-bounce
   reference with the same tracing backend, material and lighting model.
2. Implement the SHaRC update, resolve and query stages with engine-managed
   buffers, explicit synchronization and a bounded cache budget. Use sparse
   traced paths for updates. Query the cache at eligible secondary hits
   and continue tracing on misses within the configured path budget.
3. Compare uncached and cached multi-bounce paths, then evaluate SHaRC with
   ReSTIR GI. Preserve the same primary-surface shading and reservoir
   contracts. Verify cache reset and invalidation on scene changes, and
   evaluate stale entries and lighting response when objects or lights move.
4. Run Cornell Box and Intel Sponza at 1920×1080 with fixed cameras and
   motion paths. Use the path-traced quality reference and preserve the
   existing denoiser settings for matched comparisons.

## Acceptance criteria

- The cached path produces indirect lighting beyond the one-bounce baseline.
  Compare against the uncached multi-bounce reference and record bias,
  spatial leakage and temporal convergence.
- Record median and p95 GPU timings for tracing, cache update, resolve and
  query consumers, denoising and the full frame. Record ray counts, cache
  occupancy, hit rate and peak VRAM.
- Verify camera cuts, moving lights, moving geometry, level transitions,
  resize and repeatable mode switching under D3D12 validation.
- Retain ReSTIR GI as the comparison and fallback path. Decide whether
  to adopt SHaRC using the measured quality and total frame cost.

[NVIDIA SHaRC integration guide](https://github.com/NVIDIA-RTX/RTXGI/blob/main/Docs/SharcGuide.md)
