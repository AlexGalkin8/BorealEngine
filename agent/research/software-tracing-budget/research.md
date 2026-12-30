# Which software tracing configuration can reach 30 FPS?

2026-12-29 · Intel Sponza · [Timing data](timings.csv) · [HDR data](brightness.csv) · [Sources](references.md)

[Traversal checks](traversal.md) · [Fullscreen delivery](fullscreen.md) · [Frame pacing](frame-pacing.md) · The following measurements precede the software optimizations.

**Start with two surface hits, Full BRDF, both tracing grids at Half and the output at 1920 × 1080.**
The existing Half path cuts the number of receiver locations to a quarter per signal. It keeps much more
of the light behind the balcony parapet than the one-hit control. The hottest courtyard run still
exceeds 33.33 ms on the GPU. The [motion study](motion.md) measured 30.76 displayed FPS but a
41.68 ms p95 interval and two local Half GI regressions. Keep the candidate experimental.

## Native output

GPU times in ms. The Low, Medium and High columns use the existing global preset visitor applied
to clean project settings. The last columns show the **second** pass through all four views using
the proposed Half configuration. All four views used the same scene. Cameras are stationary.

| View | Low | Medium | High | Half BRDF 2 | Half p95 | Frames over 33.33 ms |
|---|---:|---:|---:|---:|---:|---:|
| Balcony | 16.50 | 40.78 | 69.44 | 29.82 | 30.05 | 0/64 |
| Courtyard | 20.16 | 47.88 | 82.83 | 33.07 | 33.40 | 5/64 |
| Arcade | 18.91 | 46.03 | 79.21 | 31.52 | 31.71 | 0/64 |
| Columns | 19.24 | 45.64 | 79.39 | 31.91 | 32.08 | 0/64 |

[Existing profiles](../../../engine/source/engine/source/renderquality.hpp) use Half / Adaptive 2×2 /
Full, and one / one / two hits with this GI method. The visitor leaves the Full BRDF switch unchanged.
It started off for all three existing profiles. The candidate changes only ray resolutions, bounce count
and Full BRDF relative to the project control. This is a separate Custom combination.

### Where time goes

The first native balcony sequence isolates the resolution change while keeping Full BRDF and two hits.
Both grids go from 2,073,600 to 518,400 receivers. Actual active ray counts depend on validity,
SSR and cache hits. GPU timings include each named stage's work across both paths.

| GPU interval | Full | Half |
|---|---:|---:|
| Graph span | 82.01 | 26.60 |
| All BVH traversal | 49.01 | 13.75 |
| ↳ Primary closest hits | 21.71 | 5.62 |
| ↳ Continuation closest hits | 18.70 | 5.07 |
| Generate bounce rays | 9.51 | 2.52 |
| NRD zones | 6.80 | 1.96 |

BVH is about 60% of the Full graph. Even eliminating the entire measured traversal would leave
about 33 ms at these clocks. Reducing the receiver grid also reduces generation, shading and denoising.
One-hit project settings at native resolution took 49.62 ms early and 56.92 ms late on the balcony.
Clock and power drift make small differences between distant segments unreliable.

### Follow-up on the worst view

The courtyard repeat used two hits at Half. The last two controls measured 33.33 and 33.28 ms,
with p95 33.59 and 33.52 ms. The following comparisons come from the same run.

- Capping directional filtering at PCF **and** reducing linear SSR from 128 to 64 steps yielded
  32.45 ms with p95 32.82 ms late in the run. The SSR list itself fell from 1.61 to 0.90 ms.
  This was a combined change. Isolate SSR first, inspect glossy surfaces, then test the shadow limit.
- Removing SSR yielded 31.98 ms late, but changes the reflection source. Pairing primaries yielded
  33.25 ms. Neither result justifies changing the hybrid method or the pairing default.
- With the hit lighting cache off, the whole graph took 35.66 ms. With Any Hit compaction off, it took 34.26 ms.
  With the sky cache off the graph took 33.31 ms, within the variation of surrounding controls.
  Keep these options on until a matched repeat shows a reason to change them.
- The separate 1920 × 991 balcony sweep records adaptive, single-grid Half, pairing, SSGI fallback,
  SSSR and diffuse-only continuation controls. Reducing only one grid still cost 52–55 ms.

## Quality check before tone mapping

Keep the existing 1920 × 991 Cycles mask registration. Use 16 static frames after 112 frames
in each configuration. Compare the mean of linear Rec.709 luminance. Positive bias means brighter.
The Half 1 control also has Full BRDF bounces off, as on a clean project with a single hit.
The first Full sample of each camera is the anchor.

| Region | Full 2 vs Cycles | Half 2 vs Cycles | Half 2 vs Full 2 | Half 1 vs Cycles |
|---|---:|---:|---:|---:|
| Balcony shaded floor | −7.07% | −8.41% | −1.44% | −71.72% |
| Balcony right wall | +5.62% | +1.78% | −3.64% | −5.03% |
| Courtyard shadow | +10.21% | +9.99% | −0.20% | −11.60% |
| Arcade floor | +17.18% | +17.33% | +0.13% | −17.26% |
| Columns floor | +11.19% | +10.96% | −0.21% | −6.38% |

Across all 18 regions the largest shift in mean brightness from Full to Half was 3.64%.
The four primary regions had mean absolute per-pixel changes of 1.70%, 4.35%, 2.58% and 2.24%
relative to their Full means. The repeat Full balcony floor mean shifted by +0.14%.
The floor's static mean absolute frame-to-frame change was 0.138% of mean Y at Full,
0.144% at Half and 0.303% at Adaptive 2×2. These checks do not measure shimmer, ghosting
or disocclusions in motion. Similar means can mask local differences. In particular,
the arcade still has a large positive error against Cycles.

## Initial investigation order

See the [motion results and next checks](motion.md#next-checks) for the updated priorities.

1. Keep the second hit and both reduced grids. Test SSR step count independently. Capture the route in
   [094](../../tasks/094-30-fps.md), including presentation intervals, before assigning a profile.
2. Check missing detail at edges. [Half](../../../engine/shaders/common/space_transform.hlsli)
   selects a fixed receiver. [Adaptive](../../../engine/shaders/lighting/indirect/adaptive_ray_sampling.hlsl)
   rotates representatives but retains discontinuities at full density. The existing
   [resolve](../../../engine/shaders/lighting/diffuse/software_gi_pixel_resolve.hlsl) weights
   depth, normal and, for reflections, roughness. Test consistent rotated Half sampling before a
   larger system. Coordinate receiver mapping, motion, NRD, sky, SSR and reconstruction. Reject new shimmer.
3. If correction is necessary, reserve additional work for glossy and high-variance tiles. Compare the
   full end-to-end cost. A roughness cutoff without valid indirect light would darken the arches.
   Consider NRD checkerboarding only if the spatial resolve fails. It can increase filter cost.
4. If the time budget still fails, inspect [bounce generation](../../../engine/shaders/lighting/indirect/ray_generation.hlsl)
   and [surface shading](../../../engine/shaders/lighting/indirect/bounce_lighting.hlsli).
   Both can fetch a hit material. Measure repeated reads and the cost of retaining compact material data
   before adding another buffer. Sky and hit caches already exist. A persistent radiance cache would
   require separate validation under moving lights and thin walls.

## Method and reproducibility

- Boreal Engine 0.1.0-dev, revision `87486537a36d84d80eb493c121861466134a110c` plus local
  Fresnel, multi-scatter and NRD tuning changes. Release x64, D3D12, RTX 3070 Ti Laptop GPU
  with driver 621.24, i7-12700H, 32 GB. No measurements on the target RTX 3060.
- A private, instrumented Showcase executable used the current engine library and shader sources.
  It fixed the cameras, used isolated Debug Menu settings, applied controls at frame boundaries
  and read the engine's frame-tagged GPU timestamps. Performance runs excluded HDR readbacks.
  The project settings, renderer and packaged executable were left intact.
- Use intel_sponza at 0 EV, sky 0.2, directional intensity 33.3, LOD0 compressed wide BLAS/TLAS,
  one sample per receiver, Mesh Decals enabled, SSR + Software Specular, default NRD, CSM reuse,
  Any Hit compaction and both caches unless overridden in the CSV. Start each segment from clean
  settings. The sweep variants inherit Full BRDF 2 unless labeled 1. The court variants inherit Half BRDF 2.
- For each timing segment discard the first 64 frames, keep the next 64. Use the span between the
  earliest list start and latest list end. Sort the 64 durations and take number 61 for p95.
  66 segments yielded 4,224 timed frames. GPU clocks under load ranged from 1215 to 1500 MHz
  in the native run. Repeated controls bound drift. No fixed-clock assumption.
- In the timing CSV, GI includes sky. Spec includes SSR. Individual intervals and BVH subcategories
  are nested within these groups. Medians need not sum. Paired dispatches can move attribution between
  groups. The submit interval is spacing between render submissions, distinct from CPU work and display time.
  The brightness CSV uses the mean Y of the reference region as the denominator for each bias.
  Static step is the mean absolute Y difference over 15 consecutive frame pairs divided by mean Y.
- Recreate each fixed view with `setLookAt(eye, eye + direction, up)`, vertical FOV 1.0212266 radians,
  near 0.1, far 10000 and output aspect. The camera order below matches the original mask set.

| View | Eye | Direction | Up |
|---|---|---|---|
| Balcony | 9.31132676, 8.31322793, −6.04067977 | 0.098424084, −0.354215145, 0.929970026 | −0.09396745, 0.51267856, 0.20521864 |
| Courtyard | −8.8, 1.72, 0.85 | 1, 0.04, −0.13 | 0, 1, 0 |
| Arcade | 6.3, 1.66, −4.8 | −1, −0.16, 0.28 | 0, 1, 0 |
| Columns | −5.9, 1.8, 4.92 | 0.48, −0.25, −1 | 0, 1, 0 |

**Handoff** — Validate 30 FPS first. Then [calibrate presets](../../tasks/095-graphics-presets.md)
around a measured Medium. Keep the current defaults while the existing HDR bias and motion tests remain open.
