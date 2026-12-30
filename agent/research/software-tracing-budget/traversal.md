# Shared wide BVH traversal at 1080p

2026-12-29 · [Task 094](../../tasks/094-30-fps.md) · [GPU data](traversal.csv) · [Linear HDR](traversal-hdr.csv) · [Motion](traversal-motion.csv)

**Recommendation.** Keep indexed traversal and test **Any Hit + Bounces** as the candidate for the
two-hit Half profile. It reduced the complete secondary closest-hit batch in every view. The whole
frame improved on Intel Sponza and Village. The additional change on many_lights was within 0.006 ms.
Keep the global default at Any Hit until foreground pacing and broader preset checks are complete.

## Fixed views

Median of the calibrated GPU frame span in milliseconds, measured from the first command list start
to the last end. P and I denote packed and indexed traversal. A compacts visibility queries only.
B adds secondary closest hits for diffuse and specular. All paths use the same material reuse and
Half GI filter correction. P+A is the control before the [traversal changes](ray-yield.md#indexed-traversal).

| View | P+A | P+B | I+A | I+B | I+B p95 | P+A to I+B |
|---|---:|---:|---:|---:|---:|---:|
| Balcony | 26.60 | 24.61 | 26.01 | 24.29 | 25.75 | −2.31 |
| Courtyard | 29.40 | 27.83 | 28.72 | 27.47 | 28.92 | −1.93 |
| Arcade | 29.04 | 26.81 | 27.51 | 26.14 | 27.40 | −2.90 |
| Columns | 29.40 | 27.53 | 28.16 | 26.31 | 26.49 | −3.09 |
| Village | 21.15 | 20.43 | 20.28 | 19.12 | 19.63 | −2.02 |
| many_lights | 8.70 | 8.60 | 8.51 | 8.51 | 8.58 | −0.19 |

The mean of the four Sponza medians fell from **28.61 to 26.05 ms** (−8.95%). With the same
compaction policy the indexed path saved 1.01 ms in A and 0.65 ms in B. Adding secondary
compaction to the indexed path saved another 1.55 ms against I+A. The implementation comparison
includes index gathering, active dispatch, stack changes, fused scene hit conversion and early
rejection of blocked sky samples. Individual changes were not timed in isolation.

| Sponza mean of medians, ms | P+A | P+B | I+A | I+B |
|---|---:|---:|---:|---:|
| Secondary closest hits, full batches | 6.26 | 4.32 | 6.03 | 4.04 |
| Terminal sky visibility, full batches | 2.22 | 2.22 | 2.05 | 2.11 |
| Shadow queries, full batches | 1.55 | 1.54 | 1.43 | 1.46 |
| Both complete bounce groups | 12.51 | 10.57 | 11.89 | 10.00 |
| Primary BVH kernels only | 6.41 | 6.43 | 6.26 | 6.44 |

The rows overlap. Batch scopes include compaction, dispatch, scatter and remap where present.
Primary BVH kernel boundaries changed because indexed traversal converts scene hits inline.
The many_lights sky intensity was zero and no terminal sky query ran. I+A to I+B cut its
secondary closest-hit batches from 0.388 to 0.315 ms. Whole-frame medians were 8.509 and 8.514 ms.

## Memory

Median dedicated GPU memory of the process in steady state, in MiB. Values for Sponza average
the four camera medians. The last two columns are separate snapshots of the current path from
D3D12MA. Village was sampled during the repeated image test. Process usage also covers driver
and other resources outside D3D12MA.

| Scene | P+A | I+B | Savings | I+B allocated | I+B blocks |
|---|---:|---:|---:|---:|---:|
| Intel Sponza | 3306.9 | 3226.8 | 80.1 | 2990.9 | 3077.6 |
| village_street | 2006.2 | 1926.4 | 79.8 | 1698.3 | 1761.1 |
| many_lights | 1648.2 | 1631.4 | 16.9 | 1381.4 | 1435.0 |

A separate memory probe logged the high-water count of **518,400 slots** in all three scenes.
The SDK requested 132,710,400 bytes for the old stack. The current shared stack requested
116,121,600 bytes. The buffer registry reported 116,129,792 allocated bytes for this stack and
2,097,152 for the active indices. The combined requested size including compaction fell from
152.27 MiB (256 + 32 + 16 + 4 bytes per slot and a four-byte count) to 112.72 MiB
(224 + 4 bytes per slot and a 16-byte header). The new allocation totals 112.75 MiB.
The 39.55 MiB request reduction and the process deltas describe different quantities.
Pool block sizes, residency and other allocations can move independently.

## Image checks

Read back the final RGBA16F color before postprocessing in separate runs. Each loop has a
64-frame warm-up, 96 moving frames and 32 stopped frames. Compare the same ticks with identical
camera transforms. Store luminance as 4 × 4 averages across the frame and a native 480 × 270 crop
on each tick. Save full-size RGB at ticks 64, 112 and 191. MAE below is the mean absolute
luminance difference divided by the control mean. Check mean drift separately to avoid cancellation.

| P+A to I+B | Frame MAE | Crop MAE | Largest absolute frame mean change | Largest absolute region mean change |
|---|---:|---:|---:|---:|
| Balcony | 0.038% | 0.019% | 0.019% | 0.317% |
| Courtyard | 0.025% | 0.017% | 0.004% | 0.036% |
| Arcade | 0.017% | 0.110% | 0.010% | 0.017% |
| Columns | 0.045% | 0.190% | 0.039% | 0.023% |
| Village | 0.070% | 0.054% | 0.020% | — |
| many_lights | 0.004% | 0.004% | 0.002% | — |

All 22 [Sponza regions](reblur-regions.csv) checked against P+A stayed below 5%.
The largest difference was above the balcony junction. Existing deviations from Full and Cycles
remain a separate issue. The worst frame-averaged log-luminance step after stopping was 0.00286 EV
for I+B versus 0.00292 EV for P+A across the six views. The balcony rose from 0.00188 to 0.00197 EV.

The results are not bit-identical. On Village, 82 of 6,220,800 full-resolution pixel comparisons
exceeded 0.1 in at least one linear RGB channel. Repeating P+A against itself gave 227 such pixels.
Repeating I+B gave 143. The second cross-run comparison gave 351. Frame MAE was 0.079% within P+A
and 0.070% within I+B, comparable to the 0.070% and 0.080% cross-run values. Individual outliers
remain, with no clear increase attributable to the traversal change in this sample.

## Motion and presentation

I+B ran the [same four camera loops](motion.md) three times. The probe submitted at a fixed
1/30 s simulation step with no application cap. VSync stayed at interval 1. All 6,912 timed
GPU spans were below 33.33 ms. The GPU median was **26.55 ms**, p95 **28.80 ms**, p99 **29.12 ms**.
The warm courtyard had the largest per-view p95 at 29.10 ms.

| Route | Timed frames | GPU median ms | GPU p95 ms | Present calls/s | p95 between calls ms |
|---|---:|---:|---:|---:|---:|
| First | 2304 | 24.62 | 26.02 | 41.14 | 26.79 |
| Second | 2304 | 26.96 | 28.59 | 37.36 | 29.38 |
| Third | 2304 | 27.30 | 29.06 | 36.51 | 29.81 |

**Hidden-window limitation.** See the [subsequent fullscreen tests](fullscreen.md) for displayed
frame intervals. The original probes launched with a hidden window. PresentMon
recorded Composed Flip and classified 4,173 of 6,912 timed presents as dropped. A diagnostic
repeat without a cap and another with a 30 FPS application cap returned no visible main window
in any sample (59 and 76 checks). The capped run produced 30.006 Present calls/s, with p95
46.24 ms between calls. Treat the display fields in the CSV as diagnostics only. The first uncapped loop lasted
about 56 s, short of the proposed 60 s minimum. Use longer loops for sign-off.

## Reproduction and limits

- Release x64, build 364, local changes over 87486537a36d. RTX 3070 Ti Laptop GPU, driver 621.24.
  Use the [four camera transforms](research.md) and the authored cameras for the other scenes.
  Village eye (1.9, 0.85, −13), target delta (0.1, −0.1, 11). many_lights eye (0, 4.8, −22.8),
  target delta (0, −4.2, 26.3). The outdoor control loops use 0.16 and 0.13 for the first two
  move coefficients and 0.13 for yaw. Keep the Sponza coefficients from the motion study.
- Both private probes use the same frame collector. The archived PackProbe retains its own shader
  tree, including fused hit-material reuse. It toggles secondary compaction inside the old predicate.
  IndexProbe links the current engine and sets the public compaction mode. Check actual GPU scopes
  for both. The fixed-view runs record calibrated command lists, with no image readback.
- 1920 × 1080 output, two 960 × 540 grids, one ray per receiver, Full BRDF, two surface hits,
  REBLUR, hybrid SSR with 64 steps, PCSS, compressed wide BLAS/TLAS at LOD0, CSM reuse and both
  caches enabled. Preserve scene colors, decals, sky and sun. Sky/sun intensity pairs were 0.2/33.3,
  1/12 and 0/2 respectively, all at 0 EV.
- Launch P, I, I, P for Sponza. The first pair is supplemental because linking overlapped the
  first P run. Use the second pair for the tables. Warm up on three courtyard segments. Visit
  balcony, courtyard, arcade and columns, then reverse, alternating ABBA and BAAB per view.
  Each segment discards 64 frames and retains 80. Each table cell has 160 measured frames.
  For Village run P then I, warm for two segments and use ABBA. For many_lights run I then P,
  warm for two segments and use BAAB. Each segment discards 64 and retains 128.
- The GPU CSV marks table rows as pooled. The clock, temperature, power and process counters
  use nearby telemetry samples roughly every 1.35 s. GPU clocks varied with load. Small
  cross-process changes need repeated checks. The HDR CSV uses qp, qi and qib for P+A, I+A
  and I+B, followed by s, v or m for the scene. The suffix 2 marks a repeat. The archived
  packquality sequence is an extra P+B comparison. No changes were made to project presets.
