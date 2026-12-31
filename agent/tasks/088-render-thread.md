# 088 — Frame threading and queue scheduling

**Status** — Implemented and [compared at 1080p](../research/software-tracing-budget/queues.md).
Keep inline submission, a four-list graph limit, automatic geometry splitting and Direct
for optional overlaps. Recheck on the [release](083-engine-release.md) hardware.

## Ownership and rollout

1. Introduce a frame packet and single-producer handoff. Keep input, window
   messages, gameplay, editor callbacks and presentation on Main. Run the
   back-buffer and editor scene render on one persistent Render Thread.
   Synchronize before consuming picks, issuing overlays or changing the scene.
2. Replace the borrowed scene with independent render data. Snapshot camera,
   lights, settings, terrain, draw changes and UI data. Retain resource owners
   through the last consumer. Route render-side mutations through the queue.
3. Allow bounded frames in flight. Recycle CPU slots after consumption and GPU
   storage after the owning fence. Drain for resize, shutdown and scene swaps.
4. Record independent graph passes in parallel. Use per-worker allocators and
   deterministic submission order. Validate barriers and profiling.
5. Move model uploads to Copy with an explicit GPU wait before first use.
   Keep copy and direct fence values separate. Exercise canceled transitions.
6. Schedule independent compute work from declared graph dependencies. Check
   cross-queue hazards, transient lifetimes and overlap in a GPU capture.
7. Implement the optional GPU Submission Thread. Defer submission cost and
   latency comparisons until the control runs before release.

## Current boundary

- Main consumes simulation data in RenderScene::prepare. Camera, lights,
  transforms, draw lists and terrain bindings belong to the renderer by
  the time the recording callback is dispatched. Only the renderer accesses
  those caches until recording completes. Main resolves pick indices after
  joining the Render Thread.
- Standalone play overlaps the next input, GameUpdate and Scene::update with
  graph recording. A single slot bounds the lead to one simulation tick.
  Main joins before reusing resources, calling overlays or presenting.
  Pending transitions, interactive Debug Menu, viewport host and overlays
  requiring exact frame state keep ordered updates. A pinned Render Graph is
  supported. Showcase opts into late HUD input.
- New static VB/IB uploads use Copy. Material textures stay on Direct. The GPU
  joins both queues before activation. Copy staging retires on copy completion.
- Render Graph can record up to four adjacent independent direct lists on the owner
  and three JobManager workers. The initial opt-ins cover shadow batch rebuilds,
  CSM receivers, directional and point shadows, screen depth hierarchy and
  screen reflection tracing. The owner joins before submission. Queue-specific
  lifetime tracking and synchronization remain prerequisites for async compute.

## GPU Submission Thread

Set `BOREAL_GPU_SUBMISSION_THREAD=1` before device creation to enable the
D3D12 submission worker. The default keeps inline submission for comparison.
Render Graph compilation, state resolution, profiling order and retirement
stay on the producer. One bounded FIFO serializes native queue waits,
command list execution and fence signals for Direct, Compute and Copy.
Packets own the pointer array. The command pools retain the lists through
GPU completion. A reserved fence is published only after enqueue succeeds.

Main flushes the CPU submission backlog before Present. This does not
wait for the GPU. CPU fence waits check submission success before blocking
on the native event. Shutdown idles queues before destroying their pools.
The worker never records lists or calls Present. Keep the choice of default
open until the final comparison.

Release x64 validation passed three device lifecycles per mode, including
a chain of 96 queue joins without intermediate CPU waits. The threaded
32-frame Intel Sponza to many_lights check enabled four recording lanes,
async point lights and Direct GI. All 32 overlays ran, including 18 frames
on the destination scene. D3D12 reported no warnings or errors. This was
a functional check only.

## Queue synchronization

The render device returns a queue-qualified fence from submission, explicit signals
and GPU waits. Direct, Compute and Copy use the same synchronization path.
A GPU wait signals the consumer under its submission lock. The model uploader
joins Copy on Direct, which remains the frame retirement timeline. See
[GPU resources](../../docs/gpu-resources.md#from-recording-to-completion).
The render device now tracks whole textures and DEFAULT buffers across all three queues.
Pending batches resolve their initial states and GPU waits in execution order.
Render Graph supports explicit Direct, Compute and Copy placement, live
hazard analysis, queue-aware slot reuse and a final Direct join. Production
passes retain their Direct default pending individual overlap measurements.

Release x64 validation covered three resource-manager teardown cycles and
ten debug-layer queue checks. Copy uploaded a known value, Compute copied
it to readback and Direct joined Compute before the final CPU wait. All six
cross-queue directions, same-queue waits, empty submissions and rejected
future values passed. The Engine harness ran Intel Sponza to many_lights
for 32 frames. Both validation runs reported zero D3D12 warnings or errors.

## Geometry recording

Depth prepass and G-buffer can partition one logical pass into multiple
ordered command lists. Worker command lists retain their own binding logs.
The first list owns clears and compiled barrier state. Subsequent lists bind
the same attachments, and the direct queue reconciles their assumed states.
A failed packed draw stays with its owner for fallback. Each list records
whole indirect groups. Terrain and the direct suffix follow GPU draws.

Release x64, RTX 3070 Ti Laptop, 1280x720, default Showcase cameras. The
Engine harness alternated geometry widths after each render join, keeping
the rest of the graph at its default width. Each scene had 30 warm-up frames
and 108 samples per width. Per-node CPU wall time includes list acquisition,
recording, joins, diagnostics and submission. The table reports medians
in microseconds for one, two and four lists respectively.

| Scene | Draw path | Depth prepass | G-buffer | Graph recording |
| --- | --- | ---: | ---: | ---: |
| Intel Sponza | GPU culling | 46 / 82 / 117 | 149 / 194 / 253 | 1397 / 1472 / 1574 |
| many_lights | GPU culling | 38 / 75 / 143 | 40 / 75 / 126 | 1602 / 1688 / 1761 |
| Intel Sponza | Direct | 243 / 224 / 244 | 242 / 236 / 300 | 1430 / 1408 / 1505 |
| many_lights | Direct | 103 / 150 / 223 | 58 / 91 / 149 | 1579 / 1640 / 1730 |

With normal GPU culling, both scenes selected one list automatically.
On direct Sponza, two lists reduced median graph latency by 23 microseconds,
though Depth prepass P95 rose from 310 to 362 microseconds. Forced four-way
recording did not improve either scene. These numbers do not measure GPU time.

Debug-layer runs covered scene changes, direct draws, GPU culling and disabled
depth prepass at widths one and four. No D3D12 warnings, errors or Pass Map
issues were reported. Across six final-frame comparisons, mean absolute RGB
differences were at most 0.013 in 8-bit values. Real frame deltas varied.
The standalone recording check also exercises shared attachments at all widths.

## Four-list recording

The owner records the first list and schedules the rest through JobManager.
A batch ends at the first conflict with any member. Each point shadow range
owns whole cubes, with four ranges of 24 for the 96-light scene. GPU profiling
accumulates their shared PointShadow path. The environment variable
`BOREAL_PARALLEL_RECORDING` selects serial (`off`), pairs (`2`) or up to
four lists (default). The graph samples the setting once per execution.

### Release x64 measurement

The Engine-loop harness used the Showcase project, default cameras, 1280x720,
no D3D12 debug layer, and 30 warm-up frames per scene. An overlay after the
render join rotated widths for the next frame through all six permutations.
Each width received 108 samples per scene. The numbers below measure elapsed
CPU time in GraphRecording::Statistics::record_ms including waits, diagnostics
and queue publication. They exclude graph compilation, allocation, Present and
GPU execution. The split was identical across widths.

| Scene | Serial, median / P95 ms | Pairs | Up to four |
| --- | ---: | ---: | ---: |
| Intel Sponza | 1.535 / 2.540 | 1.549 / 2.225 | 1.550 / 2.324 |
| many_lights | 3.191 / 4.276 | 2.828 / 3.977 | 2.465 / 3.498 |

After shadow batch warm-up, Sponza had no eligible four-way work. For
many_lights, four lists beat serial in all 18 blocks of 18 frames and pairs
in 17 blocks. Separate process runs varied substantially with run order.
Pass Map reported zero issues. A separate D3D12 validation run with the
Showcase HUD recorded 54 PointShadow worker zones over 18 many_lights
frames and no warnings or errors. See the
[recording check](../../engine/tests/render/README.md#parallel-command-recording)
for worker assignment, non-adjacent dependencies and diagnostic ordering.

A second interleaved run included the cost of splitting the original pass.
A test-only override used one PointShadow list at widths one and two, and
four ranges at width four. The many_lights graph had 43, 43 and 46 nodes
respectively. Median recording times were 2.194, 2.200 and 1.885 ms. The new
path beat the previous pair strategy in 17 of 18 blocks, saving 0.316 ms
(14.3%) by median. P95 fell from 3.666 to 2.687 ms. Intel Sponza stayed at
45 nodes with medians of 1.370, 1.360 and 1.411 ms. No stable speedup was
observed there. Compare widths within each run because absolute times drift.

## Initial two-list validation

A Release x64 Engine harness enabled the D3D12 debug layer, pinned CPU Map
and read back 1280x720 images before HUD composition. It added a point light
after frame 8 in Intel Sponza and enabled the sun in many_lights. The 32-frame
run recorded 27 overlapping worker scopes (CSM receivers and screen-space
reflections) and zero with BOREAL_PARALLEL_RECORDING=off. A static cached
shadow batch in Sponza did not launch a receiver job. This measures concurrency,
not frame time improvement. Mean absolute RGB differences in 8-bit code values
were 0.01633 and 0.00024 respectively. Two serial runs differed by 0.01165
and 0.00009. The loop used real frame deltas.

Four small graphs checked an independent pair, a CPU value dependency, two
logical textures sharing one physical slot and a guarded pass. Only the first
used a worker. Pass Map reported zero issues in these cases. The final harness
runs reported zero D3D12 warnings or errors.

## Validation

Release x64 build of Showcase passed. Temporary D3D12 validation harnesses
ran the Engine loop on an RTX 3070 Ti Laptop GPU. A Sponza to many_lights run
with the Showcase loading HUD, pinned CPU Map and changing light state ran
32 updates and 32 overlays. The CPU timeline showed nonzero intersection
of Game update and Render scene on 16 of 28 paired records. Short updates
can finish before recording starts. The test did not add sleeps. A separate
20-frame stress run included injected delays and early device access.
A test IViewportHost ran 11 Sponza frames, resized from 800x450 to 640x360,
returned two actor hits and observed three Play frames before returning to edit.
A frame-bound overlay run completed 11 updates and 11 draws, five on the
destination scene. The standalone render thread check covered early join,
exceptions on both sides and repeated handoffs. All D3D12 runs reported
zero InfoQueue warnings/errors and S_OK device status
before teardown. These checks do not establish visual parity or speedup.

Compare frame outputs and CPU/GPU timings with the sequential baseline.
Cover Showcase, viewport picking, Play, overlays, focus changes, resize,
reload, cancellation, transitions and shutdown. Check D3D12 validation,
resource retirement and latency before increasing the number of frames.
Keep the serial path for work with undeclared dependencies.
