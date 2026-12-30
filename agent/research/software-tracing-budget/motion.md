# Intel Sponza at 1080p in motion

2026-12-29 · [Task 094](../../tasks/094-30-fps.md) · [Earlier fixed views and camera transforms](research.md)

**Decision — keep the two-hit Half + 64-step SSR + PCSS configuration as a test case.**
The three routes averaged 30.76 displayed FPS, with a 41.68 ms p95 display interval.
The warm courtyard still fell below 30 FPS. Half also raised local luminance above the 5% threshold
at two contact regions. Keep project defaults and [preset calibration](../../tasks/095-graphics-presets.md) unchanged.

## Cost of SSR and shadow filtering

[Courtyard data](courtyard.csv) · 1,536 timed frames in a stationary view. Each cell has three
segments of 128 samples after 64 settling frames. All four combinations use Half in both paths.
The scene requests PCSS at 1 degree. The PCF limit changes the actual shadow resolve in this scene.

| Linear SSR steps | Directional filter | SSR ms | Shadow resolve ms | GPU span ms | GPU p95 ms |
|---:|---|---:|---:|---:|---:|
| 128 | PCSS | 1.444 | 0.337 | 31.36 | 31.78 |
| 64 | PCSS | 0.821 | 0.334 | 30.51 | 31.32 |
| 128 | PCF | 1.388 | 0.103 | 30.09 | 31.31 |
| 64 | PCF | 0.805 | 0.104 | 29.81 | 30.86 |

Medians except p95. The local SSR change saved 0.58–0.62 ms. The PCF cap saved about 0.23 ms
in Shadow resolve. Clock changes affect all passes, so the difference between total GPU medians
overstates the benefit attributable to the settings. In the last four segments with comparable clocks,
the GPU medians for both changes, the control, PCF alone and SSR alone were 30.67, 31.38, 31.23 and
30.95 ms. Preserve soft shadows. No PCF quality comparison is implied.

## Frame delivery

[Presentation data](presentation.csv) · [Completion vs display](cadence.csv) · [Warm command lists](hot-courtyard.csv)

Software GI and Software Specular at 960 × 540, two hits, Full BRDF, one ray per receiver, hybrid
SSR at 64 steps, PCSS. No software cap. The swap chain uses [Present(1, 0)](../../../engine/source/render/source/interface/d3d12/d3d12swapchain.cpp).
The timed sections contain 6,912 calls to Present, 6,701 displayed frames and 211 dropped presents.
The display interval includes the time across dropped frames. Never add the rows for segments, views and routes together.

| Route | Timed seconds | Display FPS | Display median / p95 / p99 ms | GPU median / p95 ms | GPU over budget |
|---|---:|---:|---:|---:|---:|
| 1 | 69.56 | 31.91 | 33.32 / 41.63 / 44.91 | 31.18 / 32.38 | 0.00% |
| 2 | 74.00 | 30.31 | 33.33 / 41.69 / 50.02 | 32.26 / 34.33 | 22.40% |
| 3 | 74.27 | 30.13 | 33.33 / 41.69 / 52.72 | 32.57 / 34.38 | 19.23% |
| Combined | 217.83 | **30.76** | 33.33 / **41.68** / 49.98 | 31.84 / 34.25 | 13.87% |

| View across three routes | Display FPS | Display p95 ms | GPU median / p95 ms | GPU over budget |
|---|---:|---:|---:|---:|
| Balcony | 32.24 | 41.63 | 29.38 / 31.19 | 0.00% |
| Courtyard | 29.87 | 43.86 | 33.69 / 34.50 | 55.38% |
| Arcade | 30.44 | 41.68 | 31.93 / 32.85 | 0.12% |
| Columns | 30.69 | 41.68 | 32.27 / 32.94 | 0.00% |

- **GPU.** Courtyard medians on routes 2 and 3 were both 34.04 ms, with 29.34 and 29.37 displayed FPS.
  Route 3 p95 needs about 1.26 ms less to fit 1000/30 ms. Recover about 4 ms to reach the 30 ms
  working median. The two warm runs spent 8.47 ms in Diffuse bounce and 7.27 ms in Specular bounce
  at the median. These totals combine command lists with identical names per frame. They include
  more than traversal. The 64-step SSR list cost 0.93 ms. Look inside the two bounce groups first.
- **Presentation.** The application issued 31.74 Present calls/s. The display showed 30.76 frames/s.
  45.89% of display intervals exceeded 1000/30 ms, including small deviations near the refresh boundary.
  17.58% exceeded 34 ms and 652 exceeded 40 ms. Of those 652, 19 followed a dropped present.
  Of the other 633, 484 had at most 1000/30 ms between the two render completions. Among 6,490
  consecutive displayed pairs the p95 intervals were 34.78 ms for API starts, 34.30 ms for completion,
  and 41.68 ms for display. This separates two sources of variance. The sample does not identify a
  specific compositor, driver, monitor or CPU fault.
- **Cap control.** [Separate diagnostic](cap.csv). The probe waited for 30 Hz deadlines immediately
  before Present, with VSync unchanged. After the extra courtyard warm-up, balcony and courtyard showed
  all 576 frames each, yet display p95 was 41.73 and 47.04 ms. Later 36/576 arcade and 337/576 column
  presents were dropped. Window visibility was unverified. Discard this run for overall performance
  comparisons. Repeat under controlled foreground conditions before judging the limiter.

## Image checks

[Motion metrics](motion.csv) · [Regions](regions.csv) · [Independent resolution controls](isolation.csv)

Use the Full two-hit, 128-step image at the same native 1080p pose as the control. This comparison
measures the cost of the approximations. It does not establish physical accuracy against Cycles.
The earlier [Cycles comparison](brightness.csv) has a different aspect ratio at 1920 × 991.

| View | Half 64 mean bias vs Full | Absolute error vs Full | Absolute error vs Half 128 |
|---|---:|---:|---:|
| Balcony | +0.014% | 0.646% | 0.380% |
| Courtyard | −0.035% | 1.045% | 0.515% |
| Arcade | −0.121% | 0.533% | 0.401% |
| Columns | −0.186% | 1.491% | 0.811% |

The table uses linear luminance averaged in 4 × 4 pixel blocks, across 96 moving poses.
Absolute error is the mean absolute deviation divided by the control mean. A repeat Half 64
balcony pass against itself gave 0.383% absolute error, similar to the change in SSR alone.
The near-native detail check uses a separate 480 × 270 crop at 1:1. Across those crops the mean
absolute error ranged from 0.345% to 3.296% versus Full. Mean error in log luminance decreased
after stopping on all four views. During motion the highest crop temporal residual was in the
courtyard (0.048 log units per step). Occlusion edges and sharp highlights need further review.
The residual includes sample noise and reprojection differences. It cannot certify absence of trails.

Inspect the last 16 stationary frames of each moving segment separately. The balcony's near and far
floor regions changed by +0.94% and −2.37%. The wall changed by +0.60%. Two smaller regions failed.

| Region | Half 128 vs Full | Half 64 vs Full | Only GI Half | Only reflections Half | Both Half in static control |
|---|---:|---:|---:|---:|---:|
| Floor by far arcade column | +19.93% | +18.71% | +15.74% | +1.94% | +19.16 to +19.42% |
| Balcony right junction | +14.58% | +17.60% | +6.86% | −0.27% | +6.25 to +6.97% |

The last three columns use an independent stationary run with SSR 128, two Full controls per view
and 32 frames after 64 settling frames. The balcony error depends on camera history. The same
Half 64 route repeated at +14.11% at the junction. The two adjacent strips around the arcade contact shifted
by −0.93% and −4.60% after motion. The change follows the diffuse grid and remains with SSR at 128.
The test includes sky, guide resolution, histories, filtering and upsampling in the diffuse path.
It has yet to isolate the responsible step. Treat these small, dark, visually selected regions as
regression checks. Their bias does not apply to the entire floor.

## Reproduction and data definitions

1. Use the [same Release setup and cameras](research.md#method-and-reproducibility) with fixed
   simulation step 1/30 s and no GPU capture during timings. A private instrumentation build
   recorded graph timestamps, Present entry/exit in QPC time and frame IDs. No lighting multipliers
   or preset changes. The RTX 3070 Ti Laptop rendered on a machine reporting 1920 × 1080 at 360 Hz
   on Intel Iris Xe. Gigabyte Balanced power plan. The path reported Composed Flip and SyncInterval 1.
   Under 95–100% utilization the long test sampled 1155–1485 MHz, median 1200 MHz, 95.82 W and
   86.34 °C with 4711 MiB free. The first run was faster during warm-up. Compare later routes too.
2. Use [PresentMon 2.6.1](https://github.com/GameTechDev/PresentMon/releases/tag/v2.6.1), filtered
   by PID with a unique session, v1 metrics and QPC timestamps. Join each timestamp to its enclosing
   CPU Present call, then join the frame ID to the graph. The 8,076 consecutive ETW records in
   the long run covered every measurement window. Maximum entry offset was 0.100 ms. Use
   msBetweenDisplayChange for displayed rows, msBetweenPresents for calls and QPCTime converted
   to ms plus msUntilRenderComplete for completion. Divide counts by summed intervals. Quantiles
   use nearest rank and the median uses the midpoint. The calibrated GPU span runs from the first
   command-list start to the last finish. It excludes Present and CPU time.
3. In the timing CSVs a trailing digit means balcony (0), courtyard (1), arcade (2) or columns (3).
   The optional 64 before it selects linear SSR 64. The optional pcf limits directional filtering.
   Each fixed courtyard segment has 192 frames. Discard the first Full and Half segments, measure
   128 frames per segment after 64 for history. Run 128 PCSS, 64 PCSS, 64 PCF, 128 PCF, reverse that
   order, then 64 PCF, 128 PCSS, 128 PCF and 64 PCSS. Exclude the final extra control.
4. For each moving pose restore the base camera every frame. For t = clamp((tick − 64)/duration, 0, 1)
   set a = 2πt, f = sin(a), u = (1 − cos(a))/2. Call Camera::move(0.72u, 0.36f, 0.025 sin(2a)).
   For direction d after moving, rotate x,z to (x cos r + z sin r, z cos r − x sin r) with r = 0.24f.
   Add 0.04u to d.y, retain camera up, then set the look-at target to position + d. Time ticks
   [64,640) of each 672-frame segment with duration 576. Repeat the four views in order three times.
   The route is four loops separated by camera cuts. Exclude warm-up and stationary tails.
5. For image readback use duration 96 and 192 frames per segment. Capture [64,192) of the pre-post
   RGBA16F reflection composite after asserting it is the postprocess input. The readback waits for
   the GPU. Exclude those runs from timing. Use linear Rec.709 Y. Inspect the 1:1 crop at (640,420),
   (740,360), (720,470), (720,470) respectively. Region coordinates use the 480 × 270 block grid,
   exclusive end, t0 and t1 relative to tick 64. Static controls use the same boxes.
6. In motion.csv use L = log₂(Y + 0.003) and E = Ltest − Lcontrol. evMAE is mean |E|, evStableStep
   is mean |ΔE| where |ΔLcontrol| < 0.035, and evFall is mean E where ΔLcontrol < −1.
   evStop and evSettled are mean |E| in the first five and last eight stationary frames. Jitter
   is mean |ΔL| over the last 16 frames. No motion compensation. The camera steps match across
   variants. Global frame counters advance, so random sequences can differ.
7. In presentation.csv, courtyard.csv and cap.csv times are ms except elapsed_s. N counts submits.
   d50/d95/d99 cover displayed intervals and gpu/gpu95/gpu99 cover GPU spans. overPct uses 1000/30 ms.
   prePresent includes any test limiter wait. Numeric groups identify segments. View and route rows
   pool individual frames. The bvh and terminal columns exist only in the short test with nested zones.
   In isolation.csv fulldifhalf reduces only GI, fullsphalf only reflections, and half reduces both.

## Next checks

- [Follow-up on Half GI](reblur.md) traced the arcade excess to filtering. The smaller REBLUR radii
  help both contacts. Check the remaining balcony edge error and temporal variation with two hits.
- Profile both warm bounce groups in the courtyard. Compare time per active ray, hit-material loads
  and terminal visibility. Check foreground presentation under controlled conditions in parallel
  with that investigation. Keep VSync and the presentation mode explicit in each result.
- Repeat on moving objects and lights, glossy controls, Village and many_lights before approving
  the configuration for [095](../../tasks/095-graphics-presets.md). The target RTX 3060 remains untested.
