# Half GI contact lighting and REBLUR

2026-12-29 · [30 FPS validation](../../tasks/094-30-fps.md) · [Previous motion baseline](motion.md)

The second surface hit stays enabled. Keep the existing Full profile. For diffuse REBLUR only,
interpret the prepass and maximum blur radii as pixels of the Full trace grid. A Half receiver covers
two Full pixels on each axis. A radius of 30 texels on both grids therefore doubles the screen-space
reach at Half. Each NRD instance sees a viewport as large as its own allocation. Its internal
rect-to-resource scale is 1 on both grids.

The [settings conversion](../../../engine/include/engine/render/rendersettings.h) divides both radii by
the trace divisor and clamps the local minimum to the resulting maximum. At the current defaults
this gives 30 / 15 / 7.5 texels at Full / Half / Quarter. Adaptive methods keep full-sized signals.
The [denoiser](../../../engine/source/render/source/passes/lighting/denoising/denoiser.cpp) configures
a copy. The Debug Menu retains the stored values and shows the effective radii for reduced grids.
No change to the minimum under default settings, ray count, shading, exposure, specular profile,
sky RELAX, third-party code or preset selection.

## Finding the stage

[Readbacks and paired controls](reblur-stages.csv). The table shows percent bias relative to Full
in the **same column**. GI input and filtered output exclude the receiver material. GI resolve
includes receiver reflectance. HDR includes all lighting before tone mapping. These stages have
different units. Only compare matching quantities between variants.

| Region | Prepass / max px | GI input | GI after REBLUR | GI resolve | Sky resolve | HDR |
|---|---:|---:|---:|---:|---:|---:|
| Arcade column | 30 / 30 | +0.25% | +22.06% | +25.06% | −0.43% | +17.73% |
| Arcade column | 15 / 15 | +0.29% | −1.91% | −2.42% | −0.43% | +0.38% |
| Balcony junction | 30 / 30 | −4.67% | +8.41% | +9.12% | +0.66% | +8.44% |
| Balcony junction | 15 / 15 | −4.70% | −2.35% | −2.03% | +0.66% | −0.39% |
| Adjacent wall | 30 / 30 | +7.67% | +15.97% | +15.63% | +10.40% | +15.16% |
| Adjacent wall | 15 / 15 | +7.69% | +7.38% | +7.39% | +10.40% | +8.45% |

- Segments 1 and 8 in each run use the same camera sequence and frame offsets. The second run
  reverses the settings for segments 1 and 2, then 8 and 9. Means at the inputs are close within
  each pair. The GI inputs vary across offsets and are not bit-identical across launches.
  With the opposite order, the arcade HDR bias fell from +17.96% to +2.80%, and the junction from
  +9.00% to +1.47%. The adjacent wall stayed above 5% in both orders.
- Reducing only max blur gave +19.55% at the arcade and +3.24% at the junction. Reducing only
  prepass gave +5.42% and +7.88%. Disabling both gave −11.22% at the arcade and raised temporal
  variation. Individual variants have a single random sequence. The paired test above supports
  scaling both radii.
- A strong arcade excess is already visible at the filtered output, before reconstruction. The
  remaining wall excess appears partly in the input and direct sky. This test cannot determine the
  correct physical brightness of the wall.

## Motion and temporal stability

[Regional measurements](reblur-regions.csv) · [Motion metrics](reblur-motion.csv) · [Balcony after stopping](reblur-stop.csv)

Repeat the [same four paths](motion.md#reproduction-and-data-definitions) with identical mode order
and frame offsets. Compare Half with 64 SSR steps against Full with 128, each measured in its own run.
Each movement spans 96 frames, then 32 frames at rest. The last 16 frames are the settled comparison.
The full-frame absolute error uses 4 × 4 mean Y blocks and is normalized by mean Full luminance.

| View | Absolute error before → after | Settled log jitter before → after |
|---|---:|---:|
| Balcony | 0.646% → 0.517% | 0.00114 → 0.00136 |
| Courtyard | 1.045% → 0.929% | 0.00171 → 0.00197 |
| Arcade | 0.533% → 0.484% | 0.00123 → 0.00148 |
| Columns | 1.491% → 1.213% | 0.00183 → 0.00202 |

The smaller footprint improves spatial accuracy in all four views. It increases mean absolute
frame-to-frame changes after stopping, and the residual on near-stable moving pixels also rose.
The change is a quality tradeoff. These results do not establish lower noise or faster rendering.
The two SSR values provide controls. Changing the number of steps between segments also changes
the absolute frame offsets, so the difference between segments cannot be attributed to SSR alone.

19 of the original 20 regions stayed within 5% on the first Half 64 pass, including the three
turn checks. The arcade contact dropped from +18.71% to +0.64%. The balcony junction fell from
+17.60% to +9.04% and from +14.11% to +3.36% on its repeat. A new wall strip next to this junction
went from +22.54% to +12.15% and +21.50% to +10.96% on the repeat. Keep both regions open.

## What remains on the balcony

The [independent repeat with stage readbacks](reblur-stop.csv) isolates the last 16 frames after
the turn. On the wall strip the GI input was +3.33%, filtered GI +11.14% and HDR +13.44% relative
to Full. Direct sky resolve was −15.97%. At the junction the GI input was already +15.20%, filtered
GI was +6.54% and HDR +8.16%. The wall and junction have different failure modes. Raising or
lowering the global sky multiplier would also affect parts of the scene that match the control.

A [history repair experiment](reblur-history.csv) halved the REBLUR history repair stride from
14 to 7 on the Half diffuse grid. Each run has its own Full control. For the 64-step segments this
changed settled HDR bias from +12.15% to +10.40% on the wall, +9.04% to +7.81% at the junction and
+0.64% to +0.71% at the arcade. Keep the existing stride. Both balcony regions still exceed 5%.
Compare the receiver positions, depths, normals and sample variance at this edge over multiple
frame offsets before changing another filter. Keep a separate check on the rise in temporal variation.

## Method and scope

- Same Release x64 build inputs, Intel Sponza, 1920 × 1080 at 0 EV, PCSS, Mesh Decals, one ray
  per receiver and two hits with Full BRDF. The stationary test uses 128 SSR steps, 64 settling
  frames and 32 measured frames. The original filter and candidate use a private executable with
  explicit radii. The moving validation uses the updated engine denoiser and stored 30 px settings.
  No new Cycles render. The earlier reference has a different aspect ratio.
- On the stationary and follow-up readbacks record the NRD input and output, GI and sky resolve,
  receiver guides and final linear HDR. Decode diffuse YCoCg and invert the 1/16 storage scale for
  both diffuse and sky. Use Rec.709 Y, normalized by each region's own pixel count. Sky resolve
  has already restored scene units. Odd suffixes compare Full samples at the Half receiver positions.
  Open suffixes count positive input luminance. SD columns measure deviation across frame means.
  Surface stores mean view depth. GPU readback waits invalidate performance timings.
- [Regions](reblur-regions.csv) use the 480 × 270 diagnostic grid, x1, y1 and t1 exclusive.
  The stationary and follow-up patch probes use the same bounds multiplied by 4 and divided by
  the stage's trace divisor. Extra labels above, below and lower are the three adjacent arcade
  strips in the motion CSV. Balcony floor uses x 307–314 and y 244–255. Top and wall correspond
  to the added above-junction and wall-past-junction boxes.
- [Render quality checks](../../../engine/tests/render/renderqualitycheck.cpp) cover unchanged
  Full, 1080p and adaptive profiles, reduced grids, disabled prepass, clamping and persistence
  of the source profile. Quarter has only CPU coverage in this experiment.

## GPU cost in the courtyard

[GPU timings and sampled clocks](reblur-cost.csv) · RTX 3070 Ti Laptop GPU · 1920 × 1080.
Both runs use the same stationary courtyard camera, Half, two surface hits, Full BRDF, 64 SSR steps
and PCSS. There is no texture readback in these measurements. The private Release probe uses a
30 px stored profile and doubles it for the old footprint. The effective radii were logged as 15
and 30 on the Half grid. Each segment has 64 settling frames and 128 measured frames.

The first run excludes two warm-up segments, then measures ABBA BAAB. The second excludes twelve
warm-up segments, then measures BAAB ABBA. A uses the original footprint and B uses the correction.
Each table row pools 512 measured frames. Clock, power and temperature are medians of separate
NVIDIA telemetry samples inside the timed intervals. Span runs from the first GPU start to the
last GPU end. Display cadence needs its own test.

| Run | Half radius | Filter | GPU median | GPU p95 | Frames over 33.33 ms | Clock |
|---|---:|---:|---:|---:|---:|---:|
| Short warm-up | 30 px | 0.585 | 28.96 | 31.52 | 0 | 1440 MHz |
| Short warm-up | 15 px | 0.583 | 29.02 | 29.92 | 0 | 1448 MHz |
| Long warm-up | 30 px | 0.636 | 32.54 | 34.48 | 135 | 1245 MHz |
| Long warm-up | 15 px | 0.629 | 32.38 | 34.19 | 59 | 1260 MHz |

The correction has a small effect on measured filter time. The direction of the frame median
change reverses across runs. Clocks fell during the last three warm segments, two of which used
the old radius. There is no reliable evidence of a change in throughput or pacing from the filter.
With the correction, 11.5% of the 512 warm GPU intervals still exceeded 1/30 s.

The graph schedules two [commands with each bounce label](../../../engine/source/render/source/passes/lighting/diffuse/raytracedgi.cpp).
The [first](../../../engine/source/render/source/passes/lighting/diffuse/raytracedgitracing.cpp)
traces the second surface and its sunlight. The second queries terminal sky visibility with Any Hit.
Each frame has exactly two ordered command lists per signal in this configuration. The following
subtotals are measured inside those lists. Generation and shading zones aggregate both lists.
BVH timings exclude compaction and scattering. All values are medians in milliseconds for the warm
run at 15 px. Independently computed medians may differ from their sum.

| Signal | Bounce total | Second surface | Terminal sky | Closest BVH | Sky BVH | Generate | Shade | Sun shadows |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Diffuse | 8.09 | 5.66 | 2.43 | 3.58 | 1.36 | 1.83 | 0.64 | 0.52 |
| Specular | 6.96 | 4.97 | 2.00 | 3.19 | 1.07 | 1.53 | 0.55 | 0.46 |

Together these groups cost 15.06 ms, a median 46.5% of the GPU span. The second surface cost
10.63 ms including 6.76 ms of closest-hit BVH traversal. The terminal sky segment cost 4.43 ms
including 2.44 ms of BVH traversal. Generating rays across both groups cost 3.36 ms.
The warm median exceeds the 30 ms working GPU target by 2.38 ms and the p95 exceeds the 33.33 ms
frame budget by 0.86 ms.

Next isolate active rays and material sampling per hit. [Bounce lighting](../../../engine/shaders/lighting/indirect/bounce_lighting.hlsli)
loads the hit material for direct lighting. [BRDF ray generation](../../../engine/shaders/lighting/indirect/ray_generation.hlsl)
can sample the same surface again to choose a direction. Check the texture footprint, visibility
and normal requirements before testing reuse. The timings do not isolate the cost of those loads.
