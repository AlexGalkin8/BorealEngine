# Release preset calibration

[1080p delivery](release-pacing.md) · [Software target](../../tasks/094-30-fps.md) · [Presets](../../tasks/095-graphics-presets.md)

## Decision

Keep the two diffuse interactions on Intel Sponza. At 1080p the strongest Medium candidate traces
diffuse and specular at 960 × 540. The strongest Low candidate uses 480 × 270 for both. The
existing High profile remains a full-resolution reference. The half-width profile reduced the
worst measured software median from 44.08 ms for the previous Adaptive Medium to 24.24 ms.
Quarter with two hits beat the previous one-hit Low in all five scenes. Its local image loss
at contacts and on smooth surfaces is substantial.

The repeated fullscreen routes use the **goal** profile with PCSS and 1 px geometry
error. A separate [live Medium run](release-pacing.md#auto-and-the-medium-button) with Auto on DXR
recorded 30.0017 FPS under the cap, with two intervals over 40 ms. No change to
stored custom values, denoiser defaults, frame cap, authored lighting or backend selection
is implied by a row in this comparison.

## Timing

Release x64, 31 December 2026, 0.1.0-dev build 389 plus local changes. RTX 3070 Ti Laptop GPU
on the [same laptop](release-pacing.md). Native 1920 × 1080, fixed 0 EV, traced sky, one primary
sample, Full BRDF when continuing, shared compaction including bounces, hybrid reflections,
FXAA and the existing NRD profiles. The [goal settings](../../../samples/borealshowcase/config/software_tracing_settings.json)
are the control. Software GI and hybrid reflections were active after each scene load.

The local harness used the [benchmark cameras](../../../engine/tests/render/tracingroute.hpp).
Warm 64 frames, move for 96, settle for 32 at a fixed 1/30 s step. Each reported row covers
128 frames. The other four scenes use their own camera and a small returning translation.
GPU span is the last Direct list end minus the first start using calibrated timestamps, with
two frames in flight and no color readback. There were no Compute lists. These values exclude
startup and display. The maximum DXGI local usage from four samples per view is a sample,
not a high-water mark. The [measurements](presets-time.csv) include GPU clocks and temperature
per run. Clock and power show medians above 75% utilization, falling back to the full run
when no sample crosses that threshold. Thermals varied. Do not rank close configurations
from these data.

| Intel Sponza profile | Diffuse / specular | Hits | Software median range, ms | Worst p95, ms | DXR median range, ms |
|---|---|---:|---:|---:|---:|
| Previous Low | Half / Half | 1 | 15.90–17.92 | 18.15 | 8.95–10.38 |
| Low with both hits | Half / Half | 2 | 21.12–24.48 | 24.71 | — |
| Low with Quarter specular | Half / Quarter | 2 | 15.59–17.52 | 17.72 | — |
| Low with Quarter diffuse | Quarter / Half | 2 | 14.97–17.18 | 17.33 | — |
| Low candidate | Quarter / Quarter | 2 | 9.11–10.34 | 10.59 | — |
| Previous Medium | Adaptive / Adaptive | 1 | 39.54–44.08 | 44.61 | 20.23–24.14 |
| Medium candidate | Half / Half | 2 | 21.54–24.24 | 24.59 | 11.44–13.19 |
| Goal | Half / Half | 2 | 21.57–25.40 | 25.62 | 11.75–13.49 |
| Goal with 128 SSR steps | Half / Half | 2 | 22.12–24.98 | 25.30 | — |
| Full control | Full / Full | 2 | 66.26–76.00 | 80.09 | 31.00–38.12 |
| High | Full / Full | 2 | 66.85–83.96 | 86.60 | 31.53–38.95 |

Each range spans four viewpoints. Software used two runs per view except for the Quarter
variants. The DXR controls and other scenes used one. Three of the four DXR High views exceeded
33.33 ms. The two SSR step counts overlap within run variation. The full grids cost far more
than the raster quality differences.

| Software median, ms | Previous Low | Low candidate | Previous Medium | Medium candidate | Goal | High |
|---|---:|---:|---:|---:|---:|---:|
| Village | 13.66 | 8.28 | 34.81 | 17.80 | 17.80 | 52.38 |
| many_lights | 6.41 | 5.10 | 13.80 | 8.04 | 8.02 | 18.35 |
| PBR materials | 4.60 | 3.00 | 11.74 | 5.69 | 5.89 | 15.38 |
| Cornell spheres | 6.24 | 3.86 | 15.34 | 7.87 | 9.32 | 24.82 |

In the tables, `low`, `medium`, `high` are the original global quality buttons. `lowQ2`
and `candidate` retain the corresponding non-tracing fields and change both grid sizes and
interaction count. `lowSpQ` reduces only specular, `lowGiQ` only diffuse. `lowQ1` and
`lowSpQ1` are the one-hit Quarter controls. `lowtwo` changes the hit limit alone.
`full64` changes both goal grids to Full. `fullGI` and `fullSpec` change a single grid.
`goal128` doubles the SSR step limit. The `parameters` field logs active values including
the stored PCSS option when filtering is off. Resolution codes are 1 Full, 2 Half,
4 Quarter and 8 Adaptive.

## Movement and receiver positions

The [motion table](presets-motion.csv) and [region table](presets-hdr.csv) compare pre-tonemap
linear Rec. 709 luminance at native 1080p against Full with 64 SSR steps. A separate local build
read back color after its submission fence. The harness stored FP16 averages of aligned 4 × 4
blocks. Each rectangle and time interval is half-open in block and captured-frame coordinates.
MAE is the mean absolute difference divided by the reference mean. Mean bias retains its sign.
Jitter is mean absolute frame-to-frame change in log₂(Y + 0.001) over the last 16 settled
frames. The 5% threshold is a signal to investigate a region.

| Goal vs Full | MAE | MAE in motion | Jitter, Full → goal | Worst absolute regional bias |
|---|---:|---:|---:|---:|
| Balcony | 0.518% | 0.520% | 0.001268 → 0.001922 | 11.40% |
| Courtyard | 0.902% | 0.916% | 0.002009 → 0.002704 | 0.61% |
| Arcade | 0.444% | 0.484% | 0.001321 → 0.001895 | 2.16% |
| Columns | 1.015% | 1.189% | 0.002270 → 0.002921 | 0.08% |

Two of 22 regions crossed 5% for the goal profile. Both are contacts at the right side of
the balcony. Half on each grid increased the junction by 9.32% and the adjacent wall by
11.40%. Full diffuse with Half specular reduced these to 3.19% and 4.08%. Full specular
with Half diffuse left 5.74% and 7.56%. The more expensive grid changes exceed the budget.

The [contact tests](presets-contact.csv) include alternate receiver locations, NRD parameters
and a second run with 29 extra warmup frames and a matching Full control. Fixed and alternating
receiver changes left a wall bias of 9.90–12.21%. At offset 29 the unmodified Half result
dropped to 2.88% at the junction but still measured 8.59% on the wall. The signal depends
on both the location and the sampling phase.

The [signal readbacks](presets-signals.csv) are a separate measurement using full-pixel
crops and the last 16 frames. Raw and filtered NRD inputs are demodulated. The diffuse and
specular output columns already include the material. The sky irradiance is an upstream
input, so summing the columns would count some energy twice. On the wall the first Half run
added about 7.8 percentage points from indirect diffuse and 4.2 from indirect specular to
the final signal. At offset 29 this changed to 3.9 and 5.3. Raw diffuse changed from +6.1%
to −4.8% and raw specular from −15.4% to about +0.1%. Neither raw signal explains both
runs alone.

The [material tests](presets-material.csv) use the same capture timeline and Full reference.
The PBR chart covers the material row and rough and polished samples. The Cornell masks
cover the mirror and matte spheres plus a highlight. The 99.5th percentile uses the last
16 frames. Quarter tracing with both hits raised MAE from 2.25% to 6.40% on the mirror
and from 2.48% to 4.56% on the roughness row. The original one-hit Low lost 13.46%
mean luminance on the mirror and 96.10% on the balcony near floor. The two-hit Quarter
candidate measured −2.54% and +2.09% on those same regions.

### NRD decision

Preserve the current specular REBLUR settings. Halving prepass and blur radii from 50/30
to 25/15 (`scaled`, `spfilm`, `sigSpecScale`) improved overall Sponza MAE but left
8.63% on the wall and increased mirror MAE to 3.03%. Halving only the blur radius raised
mirror MAE to 5.34% and reduced the mirror 99.5th percentile by 10.74%. Halving only the
prepass gave 3.44% MAE. Intermediate radii 35/21 kept 9.77% wall bias. A tighter
0.0025 plane distance (`tight`, `sigTight`) with 25/15 radii reduced the wall error
but increased overall balcony MAE and temporal variation. The contact table records the
input radii before the [diffuse-only scale](reblur.md).

## Comparison with Cycles

The [static table](presets-cycles.csv) uses the archived Intel Sponza Cycles reference. The
separate test renders used **1920 × 991**, the four original camera poses, vertical FOV
1.0212266 rad and fixed 0 EV. All 126 recorded channel means in the archive reproduced
within 1e-8. Cycles used Blender 5.3.1, eight bounces, seeds 37 and 171 at 128 spp each.
Boreal used 64 warmup frames and 128 stationary frames with a full-resolution FP32 mean
and population standard deviation of pre-tonemap luminance per pixel. Keep these results
separate from the 1080p motion data.

The archive masks use original pixel indices or 32 × 32 tiles in a 60 × 30 grid beginning
at (0, 15). Additional fixed rectangles project the 1080p corner coordinates about the
optical axis at the same vertical FOV. The CSV gives the actual 991-line bounds. No image
was resized. Moving rectangles were excluded. The low signal in narrow regions increases
sensitivity to path noise and geometry coverage.

| Signed mean vs Cycles | Previous Low | Previous Medium | Quarter, two hits | Medium candidate | Full |
|---|---:|---:|---:|---:|---:|
| Balcony, shaded floor, 21 × 21 | −72.2% | −73.3% | −1.6% | −7.5% | −6.3% |
| Balcony, shaded near floor | −96.4% | −97.0% | −12.1% | −13.9% | −12.9% |
| Balcony, wall past junction | −34.2% | −38.7% | −5.8% | −12.4% | −14.0% |
| Balcony, sunlit tile | +0.4% | +0.4% | +0.7% | +0.7% | +0.7% |
| Courtyard, archive all | +15.3% | −3.0% | +19.2% | +0.9% | +1.0% |
| Arcade, archive all | −3.1% | −3.1% | −0.6% | −0.5% | −0.1% |
| Columns, archive all | +9.8% | −3.9% | +13.8% | +0.1% | +0.0% |

A smaller error on one patch can coincide with a larger error elsewhere. All four
aggregate shadow masks were 7.7–12.5% brighter than Cycles with the Medium candidate
even though the shaded near floor was 13.9% darker. Full has a similar split. The largest
relative difference between the two backends using the same Medium candidate was 0.54%
over the 37 regions. Retain the material and light intensity values.

## Directional shadow control on Low

The [isolated controls](presets-shadow.csv) repeat Courtyard and Columns with the same
two-hit Quarter receivers. The last column counts new pixels above 0.1 where the Full
reference was below 0.01 in the archive mask.

| Single change from two-hit Quarter with Hard | Courtyard vs Cycles | Columns vs Cycles |
|---|---:|---:|
| None | +19.23% | +13.82% |
| Reduce mesh LOD error from 4 to 2 px | +19.21% | +13.78% |
| Increase SSR search from 32 to 64 steps | +19.21% | +13.82% |
| Increase receiver coverage from 0.5 to 3 texels | +19.22% | +13.82% |
| Compare at the exact texel center using the hardware sampler | +19.22% | +13.82% |
| One bilinear comparison at the unsnapped UV | +16.77% | +12.05% |
| Use the PCF kernel inside the Hard branch | +0.95% | +0.16% |
| Limit the directional pass to PCF | +0.95% | +0.16% |

The sampling kernel accounts for the large difference in these two views. The test
kept the same visibility comparisons, varying the filter footprint separately from
receiver culling. `pad`, `snap`, `linear` and `pcf` are isolated shader controls.
`fixpcf` selects the existing PCF limit with the production shaders. `fixlod` and
`fixssr` apply the two other individual changes, `fixlodpcf` combines geometry and
filter changes and `quarterTest` sets both grids to Quarter on the Medium candidate.

[Retiming Low with PCF](presets-pcf.csv) gave 9.13–10.37 ms on software and 5.83–6.69 ms
on DXR. Software Village, many_lights, PBR and Cornell medians were 8.64, 5.09, 2.97
and 3.77 ms. The Hard repeat measured 9.48–10.51 ms on Sponza. Small differences are
within the observed spread. There is no measured reason to force hard shadows in a
global Low preset. A scene explicitly authored with hard shadows should keep them.

The [confirmation on all four views](presets-low.csv) kept the original Low geometry,
point filtering and 32 SSR steps, with Quarter tracing, two hits and the PCF limit.
The whole-mask biases vs Cycles were +2.37%, +0.94%, −0.51% and +0.16% for Balcony,
Courtyard, Arcade and Columns. Shadow-only errors remained higher. These results precede
the separate reconstruction experiment.

## Moving geometry and lights

The [dynamic check](presets-driving.csv) ran the same camera movement and timeline with
the first-floor column actor marked Movable before preparation. It oscillated sideways
by 0.35 m. The sun rotated by up to 0.32 rad and a warm shadow-casting point light
(intensity 8, range 7 m) moved around a point 3 m in front of the initial camera.
The camera returned to the starting pose, then the scene held for 32 frames. Each of
the four 96-frame moving intervals contained a TLAS update on every frame. No full BVH
rebuild was observed during motion. The TLAS zone excludes the surface transform work.

| Profile | GPU median range during motion, ms | Worst moving p95, ms | TLAS median, ms |
|---|---:|---:|---:|
| Goal on software | 26.32–28.79 | 29.10 | 0.110–0.112 |
| Goal on DXR | 14.37–16.30 | 16.52 | 0.036 |
| Medium candidate on software | 26.42–28.86 | 29.55 | 0.112–0.113 |
| Quarter with Hard on software | 12.45–13.56 | 13.88 | 0.109–0.110 |
| Full control on software | 79.14–85.31 | 88.79 | 0.113–0.120 |

These single offscreen runs included background CPU compilation. The CSV includes CPU
render times for context. Use the dedicated fullscreen results for presentation and
repeat the dynamic run on the final revision. The comparison does not certify performance
on the desktop target.

## Missing reflection samples

The [control captures](presets-fallback.csv) isolate a separate problem on window bars and
thin edges. The specular resolve rejects incompatible surfaces. Where all samples fail, the
composite kept unoccluded environment lighting. In Courtyard, 1,481 pixels exceeded 0.015
while the Full reference stayed below 0.003. Removing only the missing-sample fallback left
291. Removing the entire specular term left six. These thresholds label comparison pixels,
not the runtime shader.

The [first local estimate](presets-local.csv) scaled the IBL by the ratio of reflected to
environment luminance of the four adjacent valid samples. It introduced dark specks next
to lit surfaces. The [updated shader](../../../engine/shaders/lighting/specular/ssr_composite.hlsl)
also checks the average reconstructed light of those neighbors. It limits only excess IBL
and retains the center's color. No neighbor, no correction. Existing valid traced samples
and the SSR weight are unchanged. The estimator cannot reconstruct a thin isolated receiver.

| [Four static views](presets-ibl.csv) | Bright before → after | Dark before → after |
|---|---:|---:|
| Goal | 2,834 → 410 | 36 → 51 |
| Medium candidate | 2,926 → 476 | 764 → 778 |
| Quarter with PCF | 6,466 → 1,099 | 974 → 1,070 |

A dark outlier swaps the two thresholds. The signed difference between the two runs stays
below 1% in all [111 measured regions](presets-ibl-hdr.csv). The [material checks](presets-ibl-materials.csv)
use `orig` and `fbn` for the goal, `low` and `fixn` for Quarter with PCF, before and after.
On the Cornell mirror, Half mean bias stayed at −0.45% and MAE changed from 2.25% to 2.26%.

The [1080p motion repeat](presets-ibl-motion.csv) reduced settled block jitter in all four
views and whole-frame MAE by 0.01–0.04 percentage points. At 991 lines mean per-pixel
standard deviation increased by up to 0.5% for the goal. The [contact regions](presets-ibl-regions.csv)
still need separate attention. In motion, the wall and junction ended 11.55% and 9.23%
above Full. At the stationary 991-line pose the same areas are 12.44% and 9.38% below
Cycles. Full itself is 13.98% and 13.09% below Cycles. Neither a uniform darkening nor a
global exposure change is supported by these measurements.

The [software A/B/B/A](presets-ibl-cost.csv) used the goal at 1080p. The median of eight
per-view medians was 23.23 ms before and 23.26 ms after. Median composite duration at
tick 72 (one sample per view and run) was 0.084 and 0.083 ms. The full-frame difference
fits the observed repeat spread. These are offscreen observations.

## Balcony history after motion

The last 16 frames of the short run exaggerate the persistent difference. Keep the existing
REBLUR radii. A smaller blur improved the late wall average against Full but left the early
error, slightly increased local temporal variation and did not improve the mirror MAE.
The separate Cycles comparison above also puts both profiles below the reference.

Repeat the [Balcony path](../../../engine/tests/render/tracingroute.hpp) at 1920 × 1080 with
the corrected reflection composite. Warm up for 64 frames, follow the 96-frame camera path
and hold the final pose for **288** frames. Start the hold at local frame 0. Keep the camera
at this pose for the entire still control. For the phase check, add 47 warmup frames before
motion to both runs. Its sample sequence overlaps the original run. Each comparison uses
Full diffuse and specular with 64 SSR steps on the same backend, camera path and time range.
The [timeline](presets-settle.csv) uses exclusive ends. The table shows signed changes in
mean luminance before tone mapping.

| Backend and profile | Junction 16–31 | Wall 16–31 | Junction 96–287 | Wall 96–287 |
|---|---:|---:|---:|---:|
| Radeon Rays, goal | +9.65% | +11.69% | +0.89% | +5.42% |
| Radeon Rays, goal, still | +2.88% | +7.04% | +0.74% | +5.21% |
| Radeon Rays, goal, 47 extra frames | +7.92% | +6.22% | +1.07% | +5.07% |
| Radeon Rays, selectable Medium | +9.94% | +11.68% | +0.82% | +5.49% |
| DXR, goal | +9.21% | +12.07% | +0.85% | +5.28% |
| DXR, selectable Medium | +9.28% | +12.13% | +0.78% | +5.34% |

The junction starts at (1264, 996) and the wall at (1308, 996), both 32 × 36 pixels.
The tile covers (1160, 920) to (1400, 1080) in 4 × 4 pixel blocks. Tile MAE compares
time-averaged block luminance. Jitter averages consecutive log luminance changes inside
each interval. Full diffuse with Half specular left +1.47% late wall error, and Half
diffuse with Full specular left +3.81%. In the goal run on Radeon Rays the near floor
and broad right wall both settled within 0.1% of Full.

A separate [signal readback](presets-settle-signals.csv) on Radeon Rays measured +5.28%
in late wall HDR. Indirect diffuse contributed +3.76 percentage points and specular +1.45.
The remaining +0.07 includes other terms and precision differences. At frames 16–31 the
two contributions were +7.58 and +4.02. Raw and filtered percentages each use the same
stage of Full as the denominator. Only the material-weighted output deltas share the HDR
denominator. Sky irradiance is already included upstream.

The `nrd` rows list the two diffuse input radii, two specular radii, sky iterations and
plane distance in that order. Reducing the specular prepass and blur radii from 50/30
to 35/25 brought the late wall to +4.71%, +4.36% with the phase shift and +4.58% on DXR.
Local tile jitter increased by 0.1%, 1.0% and 0.6% respectively. During the initial
16 frames the wall was still 13.69% over Full in the first run. On the [material
controls](presets-settle-materials.csv), 35/25 changed roughness MAE from 2.47% to 2.45%
and mirror MAE from 2.24% to 2.25%. Keeping 50 and changing only the blur to 25 raised
highlight MAE from 1.60% to 2.39%. These readbacks have no presentation or timing role.

## Matched Medium and Full on the balcony

Use the Simple Medium button through `applyRenderQuality` with 64 linear SSR steps, PCF,
2 px geometry error and two traced surface interactions. For `matched`, change only the
diffuse and specular grids from 960 × 540 to 1920 × 1080. The `high` row uses the current
High button. Keep the 1080p camera path, 0 EV, readbacks and intervals from the
[history test](#balcony-history-after-motion). The
[stage measurements](presets-matched.csv) compare each row to its own control. The
additional 47 frames shift the sample sequence on both sides of that comparison.

| Backend | Extra frames | Wall 0–15 | Wall 96–287 | Diffuse, pp | Specular, pp | Junction 96–287 |
|---|---:|---:|---:|---:|---:|---:|
| DXR | 0 | +15.02% | +5.41% | +3.85 | +1.49 | +1.43% |
| DXR | 47 | +10.00% | +5.14% | +3.63 | +1.46 | +2.11% |
| Radeon Rays | 0 | +14.83% | +5.46% | +3.86 | +1.52 | +1.39% |
| Radeon Rays | 47 | +9.95% | +5.06% | +3.59 | +1.41 | +2.31% |

The two contributions use material-weighted output and the late wall HDR denominator.
All rows compare Medium against `matched`. The late wall difference between `matched`
and High was −0.03% on DXR and −0.07% on Radeon Rays. Changes outside the tracing grids
had little effect on this patch. These tests compare resolutions within Boreal. They
cannot determine which result is closer to Cycles.

### Separate camera history from the ray sequence

Pair frame i after the camera stops in the shifted run with frame i + 47 in the
original run. Both have the same absolute frame id and stationary camera. One history
has 47 additional stationary frames. The mean G-buffer normals, trace surface normals
and view depths matched at all 12 probes in both resolutions across 241 aligned frames.
The two windows share sample indices and must not be counted as independent trials.

| Wall, frames 0–15 vs 47–62 | DXR | Radeon Rays |
|---|---:|---:|
| Medium over Full just after motion | +10.00% | +9.95% |
| Medium over Full after 47 more stationary frames | +7.08% | +7.04% |
| Medium specular, raw mean absolute difference | 0.00025% | 0.00029% |
| Medium specular, after REBLUR | +14.82% | +13.98% |
| Medium specular, after resolve | +15.04% | +14.35% |
| Full specular, after REBLUR | +2.45% | +1.74% |

The first two rows use their own Full controls. The other rows compare each stage
against the same stage after 47 more stationary frames. For raw, average the absolute
differences of the per-frame region means and divide by the later mean. For filtered
and resolved specular, compare the two means with sign. These are region averages.
Neither individual rays nor the filter's entire input neighborhood need to match.

To put the two history differences on one scale, subtract the later Medium − Full
gap from the earlier gap and divide by the later Full luminance. On DXR this leaves
3.15 percentage points, of which 2.82 come from resolved specular. On software
the figures are 3.12 and 2.80. Over frames 96–240 against 143–287, the total history
difference falls below 0.08 percentage points on both backends, but the wall still
differs by over 5% between resolutions. Inspect specular history and disocclusion
first for the short transient. Treat the longer diffuse bias as a separate problem.

### Pixel choice and ray direction

At exactly Half, [receiver selection](../../../engine/shaders/common/space_transform.hlsli)
chooses odd x and odd y. In a separate Full run, split both patches into [four groups](presets-receivers.csv)
by x and y parity. The odd/odd wall pixels at 96–287 were 0.21% brighter than all
pixels on DXR and 0.20% brighter on Radeon Rays. Their raw diffuse signal was 2.17% and
2.25% lower. Pixel choice alone does not explain the sign of the raw difference.

The test-only `mapped` shader changed the two blue-noise lookups in
[diffuse primary generation](../../../engine/shaders/lighting/diffuse/diffuse_primary.hlsl)
from the trace grid to the selected full-resolution pixel. This matches the primary
directions at shared receivers. Cache owners, secondary rays and filter neighborhoods
can still differ. Compared with Full at the same odd/odd wall pixels, the late raw
diffuse difference fell from +7.99% to +0.13% on DXR and from +8.12% to +0.20% on
Radeon Rays. The first 16 junction frames got worse in all four tests. At the original
phase the DXR error rose from +11.36% to +17.50% and Radeon Rays from +11.43% to +16.50%.
A small final difference can hide opposite changes. In the shifted software run, late
diffuse lost 1.58 percentage points and specular added 1.61.

### Stratified directions on the balcony

In the DXR-only `quad` experiment, share the two blue-noise shifts within each 2 × 2
trace tile and add offsets in quarter turns to each sample dimension. For local
coordinates (x, y) the azimuth offset is (2x + y)/4 and the radial offset is (2y + x)/4
modulo one. Keep one ray per trace pixel. The [stage data](presets-matched.csv)
reports `region_jitter` as the mean absolute change in log2(Y + 0.001) between
consecutive frames, where Y is the mean linear HDR luminance over one region.
`control_region_jitter` uses the control in the same row. This measure includes
changes in the mean as the filter converges. It cannot detect opposite changes
that cancel within a region.

| Extra frames | Junction error 0–15, Medium → quad | Junction jitter 0–15 | Wall error 96–287, Medium → quad | Wall jitter 96–287 |
|---|---:|---:|---:|---:|
| 0 | +11.36% → +5.64% | 0.00143 → 0.00523 | +5.41% → −0.61% | 0.00069 → 0.00106 |
| 47 | +8.30% → +6.86% | 0.00246 → 0.00547 | +5.14% → −0.41% | 0.00074 → 0.00094 |

Keep the current shader. With stratification the first 16 wall frames still measured
+15.53% and +10.09% against Full. Late wall variation grew by 53.5% and 26.8%
against Medium. Diffuse and specular shifts still partly canceled each other.

### Specular history controls

Keep the current REBLUR defaults. A new [DXR series](presets-matched.csv) repeated Medium
(`agebase`) and changed only one reflection parameter at a time. Use 30 accumulated
frames, 6 fast frames and a stabilization limit of 63 for the control. Keep the matched
Full captures and use the region variation measure defined above. The jitter change
uses the repeated Medium run at the corresponding phase as its reference.

| Only change | Extra frames | Wall vs Full 0–15 | Wall vs Full 16–31 | Wall vs Full 96–287 | Late wall jitter vs control |
|---|---:|---:|---:|---:|---:|
| Control (`agebase`) | 0 | +14.90% | +11.66% | +5.34% | — |
| Accumulation 12 (`age12`) | 0 | +14.39% | +10.11% | +4.84% | +62.5% |
| Fast history 4 (`agefast`) | 0 | +15.25% | +11.94% | +5.33% | -1.4% |
| Stabilization 16 (`age16`) | 0 | +14.71% | +11.39% | +5.39% | +5.4% |
| Stabilization off (`ageoff`) | 0 | +13.37% | +10.34% | +5.60% | +184.6% |
| Control (`agebase`) | 47 | +10.03% | +6.32% | +5.05% | — |
| Accumulation 12 (`age12`) | 47 | +9.50% | +4.85% | +4.70% | +60.6% |
| Fast history 4 (`agefast`) | 47 | +10.39% | +6.58% | +5.00% | -1.7% |

Reducing the accumulated history to 12 brought the late patch within 5% of Full in
both windows, at a cost of over 60% more variation in mean wall luminance. It reduced
the initial wall difference by only about half a percentage point. Shortening fast
history or stabilization alone did not resolve the transient. Keep any follow-up
localized to pixels where the previous surface or reflection is no longer valid.

### Motion check

Keep the current trace-grid sampling. The separate [four-view DXR run](presets-direction.csv)
used Medium (`stock`), its Full control and the diagnostic `mapped` shader. It improved
whole-frame MAE slightly, but increased late temporal variation in every view. In the first
16 frames after stopping, four of 19 fixed regions exceeded 5% mean error instead of two.
The floor near the right wall reached +9.64% and the area above the junction +6.98%.

| Sponza view | Moving MAE, stock → mapped | Late MAE, stock → mapped | Change in late jitter |
|---|---:|---:|---:|
| Balcony | 0.503% → 0.487% | 0.335% → 0.308% | +2.88% |
| Courtyard | 0.891% → 0.880% | 0.633% → 0.613% | +4.22% |
| Arcade | 0.471% → 0.452% | 0.244% → 0.228% | +5.41% |
| Columns | 1.134% → 1.113% | 0.530% → 0.511% | +9.90% |

Use the [motion metrics](#movement-and-receiver-positions) over each labeled interval.
`motion` covers the 96 moving frames. `turn` covers moving frames 22–26 for three additional
[regions](presets-hdr.csv) from the `half` rows. `first`, `second` and `late` cover frames
0–15, 16–31 and 96–127 after stopping. The shorter late window and FP16 block readback
differ from the 192-frame full-pixel test above. A jitter value during motion includes
scene changes. Compare stationary periods for temporal stability.
