# 047 — Hybrid reflections with Radeon Rays

Status: first SSR fallback and FidelityFX SSSR traversal implemented and benchmarked. Further reflection quality validation remains open.
Related milestone: M3–M4 rendering follow-up.

## First implementation and evidence

The hybrid path runs the existing SSR hit pass before software specular ray
generation. Hits with at least 0.95 confidence disable their software ray
slots, including subsequent visibility and bounce rays. Their shaded SSR
radiance and hit distance are supplied to the existing REBLUR input. Partial
hits keep the software fallback. The debug menu exposes Software Specular
and SSR + Software Specular modes, with the latter selected by default.

A fixed 1920×1080 Intel Sponza camera on the RTX 3070 Ti Laptop GPU in
Release used High geometry LOD, Full trace resolutions, one diffuse ray and
one diffuse bounce. The median of 30 measured frames gave:

| Mode | Specular | SSR | Reflections including composite | Diffuse + reflections |
| --- | ---: | ---: | ---: | ---: |
| Software only | 32.08 ms | — | 32.16 ms | 74.13 ms |
| SSR + full software | 32.09 ms | 1.29 ms | 33.48 ms | 75.27 ms |
| Hybrid fallback | 32.37 ms | 1.30 ms | 33.76 ms | 75.93 ms |

The reflection source preview showed high-confidence SSR coverage of about
0.07% of the screen on this camera. Increasing SSR distance from 3.2 to 12 m
and globally enabling ray compaction did not improve this workload. The
hybrid and full-software blend differed by a mean absolute RGB error of
0.267/255 after tone mapping (independently warmed histories). The GPU benefit
on more reflective scenes and in motion still needs validation.

GPU-based validation in Cornell Box at 129×75 exercised the Full, Half and
Quarter trace resolutions, including paired rays and returning to Full. The
ray counts matched the requested resolutions. D3D12 emitted no errors and
the two previously recorded warnings (#1347 and #1044).

## Shared reflection denoising

The hybrid now blends receiver-weighted screen-space and software radiance
before REBLUR. Partial hits use SSR confidence for the blend and the dominant
sample's hit distance for filtering. The final reflection composite consumes
the filtered hybrid radiance directly. Pixels without a compatible resolved
sample retain the SSR and environment fallback.

Fixed 1080p camera comparisons used identical settings and 30 timed frames.

| Scene | Previous hybrid reflection time | Shared REBLUR reflection time |
| --- | ---: | ---: |
| Cornell Box Spheres | 6.97 ms | 6.90 ms |
| Village Street | 22.83 ms | 23.01 ms |
| Test PBR Material | 5.30 ms | 5.29 ms |

The Cornell mirror's SSR coverage boundary is visibly softer. The mean
adjacent-pixel luma difference across 2,900 high-confidence SSR mask boundary
pairs decreased from 6.33 to 5.67 on an 8-bit scale. The timing differences are
small relative to the measured workload. Static and sampled motion captures
are stored locally under `engine/build/checks/hybrid-filtered`.
The D3D12 debug layer also verified switching Full, odd-size Half and
Quarter, and paired tracing in Cornell Box. It reported no errors and the
existing root-signature warning #1347.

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

## Hierarchical screen traversal comparison

The SSR settings expose Linear and AMD FidelityFX SSSR traversal. GI and
reflections share the nearest-depth hierarchy when both request it. The
existing confidence and Radeon Rays fallback remain active.

In Intel Sponza at 1080p, 0 EV, one full-resolution diffuse ray per pixel,
one diffuse bounce and a 10 m screen trace range, the median aggregate
specular cost (screen trace, software trace and reflection composite) fell
from 33.66 to 32.89 ms with SSSR. The final display-space mean absolute
channel difference was 0.020/255. The number of valid software specular
primary rays was 1,688,339 for Linear and 1,689,427 for SSSR. The default
linear reflection method remains available and unchanged. This prototype
reuses the adapted SSSR traversal with the existing REBLUR path.
