# 047 — Hybrid reflections with Radeon Rays

Status: planned. Related milestone: M3–M4 rendering follow-up.

## Scope

Fill selected screen-space reflection misses with software rays. Use the
existing SSR path first, then compare it with SSSR and denoise the selected
hybrid signal. Keep environment specular as the fallback for misses, skipped
rays and unavailable tracing. Start with opaque receivers and hit geometry.

## Plan

1. **Current SSR + Radeon Rays.** Capture current SSR at 1920×1080. Compact
   misses from reflective receivers into a ray batch with a hard budget.
   Reuse the Radeon Rays integration from [task 040](040-cornell-gi-comparison.md)
   and check whether its acceleration structure covers the test geometry
   and follows instance updates. Start with material, directional light and
   environment shading at the hit. Keep the existing composition contract and
   expose debug views for screen hits, world hits and environment fallback.
2. **Compare with SSSR.** Use the depth hierarchy from
   [task 044](044-spd-hiz-sssr.md) to evaluate SSSR as the screen-space stage.
   Compare both hybrids with denoising disabled, using the same scene, camera
   path, ray budget and hit-shading policy. Record actual fallback ray counts
   as well as the budget, since the screen-space hit rates can differ.
3. **Add a reflection denoiser.** Start with FidelityFX Reflections Denoiser
   on the selected hybrid path. Define a common raw specular radiance and
   hit-distance contract for both ray sources. Validate the required depth,
   normal, roughness and motion inputs. Compare the same hybrid path with
   denoising on and off. Keep NRD as a follow-up candidate if needed.

## Acceptance criteria

- A reflective surface retains a world-space reflection when its source
  object leaves the screen. Check a moving rigid instance, a real miss, and
  the transition between screen hit and world hit.
- Camera pans, disocclusions, cuts and resize are covered in the test path.
  Record visible flicker, trails and discontinuities. Check that resize and
  repeated mode switches pass D3D12 validation.
- At 1920×1080, record median and p95 GPU times for depth hierarchy where
  used, screen tracing, batch generation, Radeon Rays traversal, hit shading,
  denoising and total frame. Record acceleration-structure update cost,
  fallback ray counts and peak scratch footprint alongside image comparisons.

[AMD hybrid reflections reference](https://gpuopen.com/manuals/fidelityfx_sdk/samples/hybrid-reflections/)
