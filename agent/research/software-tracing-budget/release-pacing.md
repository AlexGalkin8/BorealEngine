# Release candidate timing route

[Task 094](../../tasks/094-30-fps.md) · [Earlier Sponza test](fullscreen.md) · [Limit behavior](frame-pacing.md)

**The three software routes met both uncapped targets on the laptop in all nine runs.**
Across 46,368 measured intervals, one exceeded 1000/30 ms. The longest was 33.38 ms.
Every capped route averaged 30.00 displayed FPS to two decimals. The 50–56 ms stalls from
the earlier test did not recur. The [ordinary Release check](#fullscreen-with-keyboard-input)
found six intervals over 40 ms in 3,806 displayed frames. Keep the delivery tail and
the target desktop on the release checklist.

## Setup

Release x64, build 389 over `102218c68b18` with local DXR and stable bounce sampling
changes. Core i7-12700H, 32 GB installed, RTX 3070 Ti Laptop GPU 8 GB, driver 621.24,
Gigabyte Balanced. Native 1920 × 1080 borderless fullscreen on the 360 Hz internal display.
VSync interval 1, no frame generation. These measurements cover the laptop only.
The RTX 3060, i7-8700K and 16 GB target requires a separate run.

A private instrumented Showcase linked the Release application, engine and platform with
the production frame limiter, shaders and scene loading. The harness substituted a scripted
camera before rendering, collected QPC timestamps and graph time ranges in memory and wrote
the frame data after the last submission. Gameplay input was not the camera source.
The project and user settings were left intact. Start from the
[software tracing profile](../../../samples/borealshowcase/config/software_tracing_settings.json)
with `BOREAL_RAY_TRACING=software`, `BOREAL_ASYNC_GI=0`, `BOREAL_PSO_CACHE=off`
and a separate shader cache. Use `frame_rate_limit=0` for throughput and 30 for pacing.

- Half diffuse and Half specular, one ray, two hits, Full BRDF, both caches, sun CSM reuse,
  64-step SSR with software fallback, Any Hit + Bounces compaction. Exposure 0 EV.
  Sky / sun intensities were 0.2 / 33.3 on Sponza, 1 / 12 on Village and 0 / 2 on many_lights.
- Interleave Intel Sponza → village_street → many_lights three times. Use a fresh process for
  each route. Each block has 64 excluded frames, 672 measured steps and 32 excluded frames.
  Set the render time step to 1/30 s. Each uncapped run uses four, six or thirteen blocks,
  respectively. The 30 FPS runs use four, three and three. One additional uncapped
  run forced `BOREAL_RAY_TRACING=dxr` with eight blocks on Sponza, repeating the four
  views twice. Only the backend changed. DXR does not run software compaction.
- Use the four [test camera poses](../../../engine/tests/render/tracingroute.hpp) at
  1.0212266 rad vertical FOV on Sponza and the scene camera on the other levels.
  For step `i` use `a = 2π i / 672`, `u = (1 − cos(a)) / 2` and `f = sin(a)`.
  Move by `(0.72 u, 0.36 f, 0.025 sin(2 a))` on Sponza and
  `(0.16 u, 0.13 f, 0.025 sin(2 a))` elsewhere. Rotate the target direction around Y
  by `0.24 f` or `0.13 f` radians and add `0.04 u` to its vertical component.
- [PresentMon 2.6.1](https://github.com/GameTechDev/PresentMon/releases/tag/v2.6.1),
  process ID filter, `--v1_metrics --qpc_time`. Require exactly one QPC match inside
  each measured Present call, a single swap chain, window focus, fullscreen, 1920 × 1080
  client and back buffer, expected backend and lighting modes, consecutive frame IDs,
  no graph recording issues and valid calibrated GPU timings. Discard preliminary attempts
  without foreground focus or display events. Loading, shader compilation, camera cuts and
  initial BVH builds are outside the measured intervals. All recorded motion used
  Hardware Composed Independent Flip.

## Displayed frames

Times in ms. Nearest-rank percentiles use displayed intervals. FPS equals displayed count
divided by elapsed display time. Over counts intervals strictly longer than 1000/30 ms,
including refresh jitter near 33.333 ms. Slowest 30 is the minimum FPS in a rolling group of
30 consecutive measured intervals within a single block.
The [standalone CSV reader](../../../engine/tests/render/README.md#frame-pacing-check)
reproduced all 13 runs with Windows PowerShell 5.1 and PowerShell 7. A separate calculation
matched 58,464 displayed intervals to the original QPC spans and verified the table values.

| Scene / run | Displayed | Seconds | FPS | Median | p95 | p99 | Max | Over | Dropped | Slowest 30 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Sponza 1 | 2,688 | 61.78 | 43.51 | 22.24 | 25.04 | 25.11 | 31.89 | 0.00% | 0 | 40.38 |
| Village 1 | 4,032 | 76.34 | 52.82 | 19.44 | 19.54 | 22.24 | 26.33 | 0.00% | 0 | 49.43 |
| many_lights 1 | 8,736 | 71.82 | 121.64 | 8.33 | 8.43 | 11.13 | 15.71 | 0.00% | 0 | 113.11 |
| Sponza 2 | 2,688 | 63.03 | 42.65 | 24.86 | 25.08 | 25.14 | 33.38 | 0.04% | 0 | 40.30 |
| Village 2 | 4,032 | 76.54 | 52.68 | 19.44 | 22.18 | 22.27 | 24.99 | 0.00% | 0 | 48.65 |
| many_lights 2 | 8,736 | 73.91 | 118.20 | 8.33 | 11.11 | 11.18 | 17.64 | 0.00% | 0 | 110.15 |
| Sponza 3 | 2,688 | 63.93 | 42.04 | 24.95 | 25.11 | 27.83 | 32.47 | 0.00% | 0 | 39.42 |
| Village 3 | 4,032 | 76.43 | 52.75 | 19.44 | 22.20 | 22.27 | 27.79 | 0.00% | 0 | 49.08 |
| many_lights 3 | 8,736 | 74.22 | 117.71 | 8.33 | 11.12 | 11.20 | 19.46 | 0.00% | 0 | 108.00 |
| Sponza 30 | 2,688 | 89.61 | 30.00 | 33.33 | 33.42 | 33.47 | 39.47 | 48.66% | 0 | 29.75 |
| Village 30 | 2,016 | 67.20 | 30.00 | 33.33 | 33.42 | 33.46 | 39.05 | 48.81% | 0 | 29.83 |
| many_lights 30 | 2,016 | 67.20 | 30.00 | 33.33 | 33.41 | 33.44 | 40.15 | 48.36% | 0 | 29.80 |
| Sponza DXR 1 | 5,376 | 70.04 | 76.76 | 13.88 | 13.98 | 16.71 | 19.50 | 0.00% | 0 | 69.67 |

## Submission and GPU span

Submit columns measure time between Present calls. API is the median time spent in Present.
The GPU interval spans the first and last calibrated graph commands. It excludes scanout.
The memory columns are maxima of samples every 32 frames, in MiB. Live covers engine-owned
DEFAULT allocations. Local covers the process's DXGI local segment usage. Peaks between samples
can be higher. GPU clock and temperature are the median and maximum sampled every 2.2 seconds
while free VRAM was within 100 MiB of the per-run median.

| Scene / run | Submit median | Submit p95 | API | GPU median | GPU p95 | GPU max | Live | Local | MHz | °C |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Sponza 1 | 23.27 | 24.51 | 20.66 | 23.29 | 24.29 | 24.79 | 2,668.7 | 2,894.6 | 1,485 | 86.7 |
| Village 1 | 19.01 | 19.96 | 16.40 | 18.96 | 19.85 | 20.16 | 1,375.4 | 1,594.4 | 1,440 | 87.1 |
| many_lights 1 | 8.22 | 8.79 | 5.41 | 8.13 | 8.45 | 8.67 | 1,244.3 | 1,491.4 | 1,612 | 86.9 |
| Sponza 2 | 23.85 | 24.93 | 21.26 | 24.04 | 24.62 | 24.96 | 2,668.7 | 2,894.6 | 1,470 | 86.8 |
| Village 2 | 19.04 | 20.37 | 16.43 | 19.07 | 20.27 | 20.67 | 1,375.4 | 1,594.4 | 1,395 | 87.0 |
| many_lights 2 | 8.47 | 9.10 | 5.57 | 8.50 | 8.80 | 8.87 | 1,244.4 | 1,491.4 | 1,515 | 87.0 |
| Sponza 3 | 24.23 | 25.41 | 21.63 | 24.27 | 25.16 | 25.39 | 2,668.7 | 2,894.6 | 1,455 | 86.9 |
| Village 3 | 18.99 | 20.32 | 16.44 | 18.94 | 20.20 | 20.55 | 1,375.4 | 1,594.4 | 1,425 | 86.9 |
| many_lights 3 | 8.49 | 9.18 | 5.64 | 8.50 | 8.93 | 9.01 | 1,244.4 | 1,492.5 | 1,515 | 87.0 |
| Sponza 30 | 33.33 | 33.37 | 0.44 | 22.41 | 23.74 | 32.18 | 2,668.6 | 2,893.3 | 1,605 | 86.9 |
| Village 30 | 33.33 | 33.37 | 0.44 | 16.72 | 17.25 | 17.66 | 1,375.2 | 1,592.8 | 1,755 | 85.3 |
| many_lights 30 | 33.33 | 33.36 | 0.43 | 12.45 | 12.60 | 13.11 | 1,244.1 | 1,491.3 | 945 | 75.2 |
| Sponza DXR 1 | 13.13 | 14.26 | 10.61 | 13.09 | 14.14 | 14.34 | 2,664.6 | 2,803.2 | 1,402 | 87.0 |

## 30 FPS limiter

The following measurements cover the three capped runs only. Work is the median CPU time
from frame entry to the wait. Sleep is the median requested duration. Wake error includes
timer programming and the blocking wait. Lateness includes the final busy wait.

| Scene / cap | Work | Sleep | Wake p99 | Wake max | Max lateness | Display > 40 ms | Display > 49 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Sponza 30 | 2.40 | 29.48 | 0.784 | 7.41 | 6.61 | 0 | 0 |
| Village 30 | 2.23 | 29.65 | 0.772 | 4.34 | 3.54 | 0 | 0 |
| many_lights 30 | 2.80 | 29.09 | 0.799 | 3.48 | 2.68 | 1 | 0 |

The 360 Hz display normally shows a capped frame for 12 refreshes. In 6,671 of 6,720
recorded intervals, rounding the interval length to the nearest refresh gave 12.
That is why nearly half of the times in the Over column can cross the exact frame budget
by a fraction of a millisecond even when there is no dropped frame.

- Sponza ticks 2,122 and 912 took 39.47 and 38.97 ms on screen. The frame limiter
  finished 6.61 and 4.34 ms late. The GPU had completed the timed work 14.11 and
  11.36 ms before Present. In these cases inspect the wake-up, including scheduling.
- The longest many_lights interval was 40.15 ms at tick 1,402. Present calls were
  33.33 ms apart, the limiter was on time and the GPU work had finished 17.57 ms
  earlier. The extra time was in presentation or scanout. This trace does not identify
  a driver or compositor cause.
- The slowest rolling 30 under the cap averaged 29.75 FPS. These were scripted runs.
  The [input test](#fullscreen-with-keyboard-input) below uses the regular executable.
  Repeat on the selected release revision and target device.

## Fullscreen with keyboard input

The regular Release x64 Showcase from the clean rebuild on 31 December used the same
software profile, 30 FPS cap and 360 Hz display. This run included the reflection fallback
fix. The profile uses PCSS and differs from the Medium button. Start in the courtyard,
move sideways and forward with short Shift and direction key presses, then use F6 to
select `village_street` and move again. Both captures include pauses between inputs.
Start each process-filtered trace after the level loads. Exclude startup and the menu.
The importer reported 4.74 and 1.35 s respectively.

PresentMon recorded Hardware Composed Independent Flip throughout. The desktop ran at
1920 × 1080 with a fullscreen window. Only the scripted test checks focus and render size
on every frame. Input was checked in the viewport. The trace's input field contained no
events, so these captures cannot measure input latency.

| Scene | Displayed | Seconds | FPS | Median ms | p95 | p99 | Max | Over | Dropped | Slowest 30 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Sponza | 1,948 | 64.93 | 30.0005 | 33.333 | 33.429 | 33.472 | 41.75 | 47.48% | 0 | 29.75 |
| Village | 1,858 | 61.94 | 29.9977 | 33.333 | 33.415 | 33.472 | 42.05 | 48.60% | 0 | 29.74 |

In 3,774 of 3,806 intervals (99.16%), the display duration rounded to 12 refreshes.
Six exceeded 40 ms. Of nine spanning at least 14 refreshes after rounding, eight had
Present calls 33.31–33.34 ms apart. All eight were followed by a display
interval below 29 ms. Only one Present gap exceeded 35 ms, at 39.70 ms on Village.
Median GPU active times were 23.82 and 18.02 ms. Their maxima were 31.00 and 25.72 ms.

- In Sponza the 40.02 ms interval had a 33.32 ms Present gap. Render completion
  followed Present entry by 1.02 ms and display followed by 9.27 ms. In contrast,
  the 41.75 ms interval had 7.53 ms until completion and 11.03 ms until display.
- In Village three long intervals started 605 frames apart (about 20.17 s). Those
  frames spent 7.83–8.87 ms from Present entry to completion instead of the usual
  1.04 ms. One also spent 7.61 ms inside Present. These intervals overlap and must
  not be added together.
- The regular build confirms the average on this hardware. It does not sustain an exact
  30 FPS minimum over every rolling second. Increasing the spin duration cannot correct
  a late display that follows a punctual call. The [timer-only test](frame-pacing.md#isolating-rare-delays)
  reproduced periodic wake delays outside the engine. Keep the release check open.

## Auto and the Medium button

Run the regular Release x64 Showcase with the same fullscreen profile in a private settings
directory, leave `BOREAL_RAY_TRACING` unset and select **Render → Render quality → Medium**.
The log reported Auto → DXR, 401 BLAS and 3,738,848 triangles in Intel Sponza. The live menu
showed 2 px mesh error, PCF, six FXAA steps, two Full BRDF hits, Half for both grids, 64 SSR
steps and XeGTAO 2/4. The saved layout recorded Medium in all eight categories.

This run covers the courtyard with short keyboard inputs and pauses. The trace starts
after the selection and includes hiding the menu. It is separate from the repeated
scripted software runs. It cannot establish an uncapped frame rate or input latency.
The 30 FPS cap, output resolution, display and VSync settings match the keyboard test.
PresentMon recorded one swap chain in Hardware Composed Independent Flip. The process
was selected by ID. The CSV reader under both PowerShell versions and a separate
calculation from the QPC timestamps and display delays agree.

| Displayed | Seconds | FPS | Median ms | p95 | p99 | Max | Over | Dropped | Slowest 30 |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 2,039 | 67.963 | 30.0017 | 33.333 | 33.386 | 36.127 | 40.959 | 49.04% | 0 | 29.75 |

Of those intervals, 1,984 rounded to 12 refreshes at 360 Hz. The initial interval in the
trace was 22.25 ms. Excluding the first six seconds of the run leaves 1,860 intervals
at 29.9978 FPS, p95 33.38 ms and the same maximum. Median GPU active time was 13.62 ms
and the peak was 20.49 ms. This is PresentMon activity, separate from a graph timestamp span.

| Time, s | Gap between Present calls, ms | In Present | GPU active | Until rendered | Until displayed | Display interval | Next interval |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 36.748 | 33.209 | 0.698 | 13.505 | 1.067 | 10.265 | 40.959 | 25.732 |
| 58.981 | 33.351 | 5.728 | 13.814 | 1.445 | 9.677 | 40.385 | 26.291 |

These were the only intervals over 40 ms. For each, the gap between Present calls plus
the change in time until display reproduces the observed interval. The median time until
display was 2.64 ms. Neither long interval followed a late submission. The data cannot
identify a particular compositor or driver cause. Two other intervals between Present
calls reached 36.08 and 39.20 ms. The [event spacing](frame-pacing.md#timing-between-rare-events)
resembled the earlier software runs. Inspect submission and display on target hardware.
