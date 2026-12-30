# Intel Sponza fullscreen frame delivery

2026-12-29 · [Task 094](../../tasks/094-30-fps.md) · [Per-view data](fullscreen.csv) · [Traversal and HDR](traversal.md)

**Three uncapped routes meet the 30 FPS throughput and p95 targets on this laptop.**
PresentMon recorded 8,064 displayed frames and zero drops across 217.01 seconds of motion.
The slowest rolling 30 displayed intervals averaged 33.75 FPS. Two individual intervals
exceeded 33.333 ms by less than 0.06 ms. The separate 30 FPS limiter test had two visible
stalls. Keep the release check open.

## Fullscreen results

Each route contains 2,688 measured frames. Times are milliseconds. The summary pools intervals
from all three foreground routes. Displayed FPS is the number shown divided by display time.

| Run | Seconds | Display FPS | Display median | p95 | p99 | Longest | GPU median | GPU p95 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Uncapped A | 71.385 | 37.655 | 27.74 | 30.46 | 30.59 | 31.67 | 26.82 | 28.46 |
| Uncapped B | 73.654 | 36.495 | 27.77 | 30.57 | 30.61 | 33.39 | 27.43 | 29.41 |
| Uncapped C | 71.971 | 37.348 | 27.76 | 30.57 | 30.61 | 33.36 | 27.56 | 29.31 |
| Uncapped pooled | 217.010 | 37.159 | 27.76 | 30.56 | 30.61 | 33.39 | 27.18 | 29.30 |
| Test cap at 30 FPS | 89.599 | 30.000 | 33.33 | 36.12 | 36.16 | 55.61 | 24.92 | 26.67 |

| View, uncapped | Display FPS | Display p95 | Display p99 | GPU median | GPU p95 | GPU max |
|---|---:|---:|---:|---:|---:|---:|
| Balcony | 41.02 | 27.79 | 27.85 | 24.59 | 26.30 | 26.71 |
| Courtyard | 34.89 | 30.59 | 30.64 | 28.54 | 29.51 | 30.40 |
| Arcade | 36.74 | 27.87 | 30.58 | 27.12 | 28.11 | 28.37 |
| Columns | 36.52 | 27.89 | 30.58 | 27.40 | 28.37 | 29.61 |

The courtyard is the tightest GPU case. Median diffuse and reflection spans were 13.10 and
11.76 ms there. The maximum calibrated GPU span across all uncapped frames was 30.40 ms.

## What broke the cap

The probe used a software deadline before Present, with sleep and a short yield loop.
This test-only limiter is separate from the sample settings. VSync stayed enabled.
At 360 Hz, 12 refresh periods nominally equal 33.333 ms. Of 2,688 displayed intervals,
2,068 rounded to 12 periods, 302 to 11 and 302 to 13. Small variations around 12 periods
make a strict count above 33.333 ms sensitive to measurement jitter. There were 309 above
34 ms, two above 40 ms and zero dropped presents.

| Courtyard probe frame, zero based | Display interval | Between Present calls | GPU span | Last timed GPU command end to Present entry |
|---|---:|---:|---:|---:|
| 1382 | 55.61 | 55.46 | 24.59 | 25.34 |
| 1446 | 50.04 | 49.06 | 26.40 | 18.11 |

Both delays were already visible at Present entry. The measured GPU work had finished
well ahead of that call. The next two call intervals were 11.17 and 17.60 ms respectively as
the limiter caught up. Separately, four consecutive courtyard frames (859–862) spent
33.78–34.15 ms on GPU. Those frames did not coincide with the two stalls.

The [frame pacing follow-up](frame-pacing.md) records work before the wait, requested
and actual sleep, deadline error, Present entry and display changes. For an uncapped rerun
with the updated sample profile set `engine.frame_rate_limit` to 0.

## Reproduction and limits

- Release x64 instrumented Showcase, build 364 plus local changes over 87486537a36d.
  Core i7-12700H, 32 GB installed, RTX 3070 Ti Laptop GPU 8 GB, driver 621.24,
  Gigabyte Balanced, 1920 × 1080 at 360 Hz. The engine uses borderless fullscreen.
  All measured fullscreen frames used Hardware Composed Independent Flip, sync interval 1.
- The [optional profile](../../../docs/command-line.md#fullscreen-software-tracing-check)
  requests the same rendering budgets for the ordinary sample. The probe applied these
  budgets directly, drove the camera and optionally paced Present. The profile alone does
  not replay the route. No generation of intermediate frames or upscaling of the final image.
- Same [indexed two-hit settings](traversal.md#reproduction-and-limits), including Full BRDF,
  one ray per receiver, two 960 × 540 grids, REBLUR, Any Hit + Bounces, PCSS and 64 SSR steps.
  Sky 0.2, sun 33.3, 0 EV. Keep authored materials and mesh decals. Check for saved overrides.
- Replay balcony, courtyard, arcade and columns from the [motion study](motion.md) at a
  fixed 1/30 s simulation step. Use 768 frames per view, discard the first 64 and last 32,
  and retain 672 motion intervals. Exclude loading and camera cuts. Match each PresentMon
  QPC timestamp to the corresponding CPU Present call and engine frame ID. GPU span uses
  the first calibrated list start and last list end. Quantiles use nearest rank except median.
  The rolling minimum uses 30 consecutive displayed intervals inside each moving segment.
- Record fullscreen flag, client size, swap-chain dimensions and foreground status at every
  Present. Both sizes stayed 1920 × 1080. The CSV includes all runs. Exclude `walkfs` lap 1
  because only 395 samples had focus. A and B are `walkfs` laps 2 and 3. Then run `walkfscap`
  and finally `walkfsrepeat` for C. All four retained runs had focus on every measured frame.
  The earlier `walkfront` and `walkfrontcap` rows are windowed diagnostics. Their focus was
  sampled about every 1.35 s, with changes marked unknown. They do not enter these results.
- Median clocks for A, B and C were 1,260, 1,215 and 1,215 MHz. Median temperatures were
  86.6, 86.5 and 86.5 °C. Process dedicated memory was about 3,228 MiB. The capped run
  had a median 1,440 MHz and 77% GPU utilization. Avoid comparing those GPU costs as a speedup.
- Static scene with a moving camera. Check dynamic objects, moving lights, other scenes,
  image quality and the shipping build on the target machine before release sign-off.
