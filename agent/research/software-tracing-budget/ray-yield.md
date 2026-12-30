# Second bounce efficiency in Intel Sponza

2026-12-29 · [30 FPS validation](../../tasks/094-30-fps.md) · [Material reuse](bounce.md)

**7.46–8.98% of active closest-hit rays return positive radiance.** Zero radiance often comes
from a valid occlusion result. In 93.68–94.08% of the zero-return paths the ray hit a surface,
its direct lighting returned zero and a subsequent sky test found a blocker. A hit counter
alone would indicate 97–98% geometry hits.

## What came back

[Per-signal counters](ray-yield.csv) · Average rays per frame summed across diffuse and specular.
Each signal has 518,400 candidate slots. A ray is active if `max_t > 0` in the input to the
second closest-hit query. Count `any(path.radiance > 0)` after terminal shading, on active
slots only. All active misses returned light. Positive results on inactive cache consumers
are tracked separately and excluded. Counts below are rounded independently.

| Camera | Active | Miss to sky | Hit with direct light | Newly lit by terminal sky | Positive | Positive / active |
|---|---:|---:|---:|---:|---:|---:|
| Balcony | 445,081 | 7,314 | 20,987 | 4,887 | 33,187 | 7.46% |
| Courtyard | 565,544 | 13,768 | 28,014 | 9,017 | 50,799 | 8.98% |
| Arcade | 533,694 | 8,962 | 25,892 | 6,449 | 41,304 | 7.74% |
| Columns | 521,126 | 11,731 | 21,244 | 8,054 | 41,029 | 7.87% |

The three categories are disjoint. A hit with direct light may also see the sky.
The last column measures the fraction of active paths returning light. At the
[bounce return](../../../engine/shaders/lighting/indirect/bounce_lighting.hlsli), some
diffuse paths still have a deferred cosine-sample BRDF weight. Other receivers may share
their incoming radiance. [Primary lighting](../../../engine/shaders/lighting/indirect/primary_lighting.hlsli)
applies this weight, specular receiver weights and SSR confidence later. This boundary isolates
the query result before resolve, denoising and tone mapping. A nonzero return is a potential
contribution, not a count of changed screen pixels.

The counter also bins positive returns below linear Y thresholds of 0.0001, 0.001 and 0.01.
Values below 0.01 represent 11.5–13.8% of positive paths but only 0.16–0.23% of summed path Y.
This statistic mixes unweighted and weighted returns. A threshold on the result would arrive
too late to save traversal and could bias shadowed regions.

## Terminal sky

The [sky cache](../../../engine/shaders/lighting/indirect/bounce_lighting.hlsli) shares
visibility for compatible paths. Count each actual terminal ray once, including a representative
that may have zero weight of its own. Classify by the any-hit miss flag. An open ray may serve
several followers. Never sum these rays with the positive closest-hit count.

| Camera | Actual any-hit rays | Open | Open / active | Requests served by another ray |
|---|---:|---:|---:|---:|
| Balcony | 286,398 | 5,976 | 2.09% | 125,746 |
| Courtyard | 414,038 | 10,062 | 2.43% | 103,842 |
| Arcade | 377,667 | 7,338 | 1.94% | 115,075 |
| Columns | 373,861 | 8,533 | 2.28% | 103,951 |

Terminal sky turns 4,887–9,017 otherwise black paths positive. Removing those queries
would lose light in addition to the sky that reinforces already lit paths.

## Measuring the cost of zero returns

[GPU timings by signal and stage](ray-yield-timing.csv) · GPU timestamps in milliseconds.
For each frame replay the original batch and a masked batch, alternating their order each frame.
Keep origins, directions, distances, slot indices and dispatch capacity. Only set `max_t = 0`
for excluded entries. Use the same backend and normal compaction mode. For closest hit the
mask uses the **completed** path. For terminal visibility it keeps only open representatives.
Time the nested `BVH traversal` region without the mask pass. Record the enclosing batch
separately. Each combined result sums both signals per frame before computing medians.

| Camera | All closest | Positive only | Paired saving | Zero only / all, separate run | All sky | Open only | Paired sky saving |
|---|---:|---:|---:|---:|---:|---:|---:|
| Balcony | 5.61 | 1.50 | 4.12 | 5.66 / 5.80 | 1.62 | 0.39 | 1.18 |
| Courtyard | 6.52 | 1.92 | 4.59 | 6.58 / 6.72 | 2.30 | 0.44 | 1.83 |
| Arcade | 6.15 | 1.72 | 4.45 | 6.28 / 6.43 | 2.11 | 0.41 | 1.70 |
| Columns | 6.42 | 1.69 | 4.72 | 6.66 / 6.79 | 2.12 | 0.42 | 1.69 |

The paired saving is the median of per-frame differences. Subtracting separately rounded
medians can give a different result. All-ray closest replays were within 0.02 ms of the
original traversal. Swapping the replay order changed the closest-hit saving by at most
0.02 ms. Masks that keep only zero returns still take about 98% of a full traversal.
Separate dispatches share no work, and sparse groups, memory access and long paths make
subset timings non-additive. The 4.12–4.72 ms gap requires advance knowledge of visibility
and lighting. It is an opportunity estimate for this layout. A blocked query can be
essential for preventing leaks. No such mask runs in the engine.

## Original packed implementation

All numbers below describe the packed version before the indexed traversal change.

[Compaction A/B](ray-yield-compaction.csv) · The new **Any Hit + Bounces** option retains
the existing any-hit packing and also packs active GI and specular secondary closest-hit rays.
The existing wave compactor selects only on `max_t > 0`, then restores the hit indices before
TLAS remapping. The original lighting and sampling code sees the same ray slots. This skips
empty work in the input grid, including cache consumers and rejected samples. It preserves
active rays whose radiance will be zero. Sorting of primary rays remains independent.

Select it under Ray Tracing → Shared → Traversal → Ray Compaction, or in the bounce settings.
The project setting is `"ray_compaction": "any_hit_and_bounces"`. The previous values
`off` and `any_hit` keep their behavior. The default remains `any_hit`.

| Camera | Closest BVH | Pack and scatter | Entire closest batch | Batch saved | GPU frame span | p95 frame span |
|---|---:|---:|---:|---:|---:|---:|
| Balcony | 5.73 → 3.35 | 0.20 | 5.81 → 3.63 | 2.18 | 27.59 → 25.23 | 28.37 → 26.42 |
| Courtyard | 6.80 → 4.69 | 0.21 | 6.89 → 5.00 | 1.89 | 31.07 → 29.40 | 31.28 → 29.69 |
| Arcade | 6.44 → 4.29 | 0.21 | 6.53 → 4.59 | 1.94 | 29.67 → 27.94 | 31.42 → 28.06 |
| Columns | 7.03 → 4.56 | 0.21 | 7.12 → 4.87 | 2.25 | 31.07 → 28.85 | 31.90 → 29.98 |

The full batch includes compaction, traversal, scatter and TLAS remapping. The mean of
the four frame medians fell from 29.85 to 27.85 ms. Do not add these savings to the
masked replay estimates. The replay and compaction sweeps used the same baseline settings.
Frame spans cover GPU work from the earliest queue start through the last queue end.
Displayed frame intervals still need a separate motion test.

## Image checks

[HDR errors](ray-yield-quality.csv) · [Receiver regions](ray-yield-regions.csv)
Compare the saved fused baseline and the packed version on the same four moving sequences.
For each camera capture 128 pre-tonemap HDR luminance frames, averaged in 4 × 4 pixel tiles,
and full-resolution RGB at indices 64, 112 and 191. The mean absolute luminance difference
normalized by baseline mean ranges from 0.015% to 0.034%. The largest absolute mean bias
among 22 regions was 0.248% above the balcony junction. Worst normalized full-resolution
RGB MAE was 0.055%. The last 16 frames of each route showed no increase in mean absolute
log-luminance change. The two runs differ slightly. These checks cover Sponza, with no
claim about all materials or other scenes.

The Release x64 Showcase build and render quality check passed. The updated
[wide BVH test](../../../engine/tests/render/radeonwidebvhcheck.cpp) compared both
bounce stages against the native reference using nonzero offsets. D3D12 GPU-based
validation reported zero errors and zero warnings.

## Indexed traversal

For unsorted compacted batches on the shared wide BLAS/TLAS, one buffer stores an active
count, dispatch arguments and original ray indices. Traversal reads the original ray and writes the
original hit slot. The compactor writes misses for inactive slots. This removes the packed
ray and hit copies and the scatter dispatch on this path. Sorted rays still use contiguous
storage and scatter. The SDK keeps its own traversal and hit conversion dispatch.

The wide traversal stack now groups entries by depth. The terminal sky resolve checks
visibility before reading ray and material data. Active occlusion queries still run.
Release, shader checks and the D3D12 wide BVH regression passed, including full and empty
batches. Timing and HDR comparisons are deferred to the final run. Keep the compaction
mode fixed when comparing revisions, then test enabling secondary compaction separately.

## Shared traversal follow-up

The [shared BLAS/TLAS shader](../../../engine/shaders/raytracing/traversal/radeon_shared_wide_trace.hlsl)
now converts the final closest hit to a global primitive and corrects mirrored barycentrics
before its store. Sorted rays scatter an already converted hit. Any-hit queries still write
only visibility. The [same helper](../../../engine/shaders/raytracing/ray_hit_remap.hlsli)
converts SDK hits separately. Include the old *Remap TLAS hits* region in the baseline when
comparing full batches. The fused work now belongs to *BVH traversal*.

The overflow stack uses dispatch order even when input rays are indexed. Each compressed
sibling group stores a BLAS-local parent. The stack unwinds its children before the next
TLAS entry can change the current instance. A lone TLAS child is visited directly even if
the other box has a smaller entry distance but an invalid interval.

The layered D3D12 test uses a mirrored instance, 128 overlapping projected bounds, rays in
both directions and a deliberately short primitive table. It compares contiguous, sorted
and indexed batches to a native reference with CPU-translated IDs. Benchmark these changes
together with the indexed path at the end of the software optimization pass.

## Active dispatch and scratch memory

The [compactor](../../../engine/shaders/raytracing/ray_compaction.hlsl) writes the exact count,
three dispatch arguments and the ray permutation into the same allocation. Each packed index
divisible by 128 increments the X group count once. The existing reset writes (0, 1, 1).
The resulting dispatch covers exactly ceil(active / 128) groups, including zero for an
empty batch. The last group still checks the exact count. The buffer switches from UAV to
combined shader resource and indirect argument state before ExecuteIndirect. No CPU readback
or separate argument-building dispatch is needed in the renderer.

This applies to indexed shared wide traversal only. Any Hit is the default compaction
mode. Any Hit + Bounces also covers secondary GI and specular closest hits. Direct,
sorted and SDK submissions retain their dispatch schedules.

[Shared constants](../../../engine/shaders/shared/ray_traversal.hlsli) define the stack
and the index header on both sides. The shader stores eight of 64 stack entries in LDS.
Scratch therefore requests 56 words per input slot, or 224 bytes instead of 256. At
1920 × 1080 slots the difference is 63.28 MiB in requested stack storage. The index
header grew by 12 bytes per buffer. The pool retains its largest allocation, so a prior
SDK trace or larger batch can mask the reduction. Compaction changes dispatch size only.
The GPU allocator, alignment and the rest of the frame also affect resident memory.

In the final comparison include the compactor atomics, the state transition and indirect
execution in batch timings. Check dense and sparse workloads separately. For memory
comparisons use fresh launches and report both requested bytes and actual allocations.

## Reproduction notes

- Release x64 on RTX 3070 Ti Laptop, compressed wide BLAS/TLAS at LOD0. Use the same
  [camera poses](research.md) and [two-hit profile](bounce.md) at 1920 × 1080 with
  both trace grids at 960 × 540. Full BRDF, 1 spp, PCSS, 64 SSR steps, REBLUR, sun CSM
  reuse, both caches and mesh decals enabled. Sky 0.2, sun 33.3, 0 EV.
- Per-frame counts use a private probe around terminal shading in
  [traceBounce](../../../engine/source/render/source/passes/lighting/diffuse/raytracedgitracing.cpp).
  Reduce 64-slot groups into counters before and after the terminal resolve. Read back only
  the group sums after the frame fence. Visit the views in table order and then reverse.
  Discard 64 frames and count 64 per visit. Two counter runs agreed within 0.001 percentage
  point by signal on positive fraction. No invalid source indices, negative returns,
  or nonfinite radiance or throughput. The counter CSV uses the run with unique sky counts.
- Replay timing uses separate runs for positive-only closest hits, zero-only closest hits
  and open-only terminal rays. Warm up on four courtyard segments, visit the cameras in
  table order and then reverse. Discard 64 frames and measure 80 per segment. No counter
  or image readbacks in timing runs. Use the same ray buffers after shading and replay
  into scratch buffers after their last consumer. The diagnostic probes stay out of production.
- The practical A/B uses a private binary switching only the secondary compaction predicate.
  Warm up for six courtyard segments. Run baseline, packed, packed, baseline per camera,
  with the same 64 + 80 frames per segment. Each variant has 160 measured frames per camera.
  Graphics clocks varied. Packed median clocks were 15–75 MHz lower than baseline per
  pooled view. Compare the full closest batch to include the overhead of restoring order.
