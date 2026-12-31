# 096 — DXR backend for IRayTracing

**2026-12-31 · Stage 5 checked on RTX 3070 Ti Laptop · Release revision and target device pending**

The rendering thread requested the design after the [polish checks](083-engine-release.md#project-and-pass-polish).
Milestone — [v0.1.0 hardware tracing](083-engine-release.md#hardware-ray-tracing).

## Outcome and boundaries

Run the same ray batches through the existing software backend or D3D12 inline ray tracing.
Keep ray generation, materials, Mesh Decals, hit lighting, bounce budgets, history and NRD shared.
Compare against software before changing any quality setting. Leave raster shadows and screen-space
traces intact. ReSTIR GI, NRC, procedural geometry and async compute stay outside this milestone.

```text
G-buffer → diffuse / specular generation → RayTraceBatch
                                                │
                                      IRayTracing (one per scene)
                                     /                         \
                         D3D12RadeonRays                  D3D12Dxr
                         software BVH                 BLAS + TLAS + RayQuery
                                     \                         /
                                global surface hit or visibility
                                                │
                          existing hit lighting → continuations → NRD
```

Use [DXR Tier 1.1 inline queries](https://devblogs.microsoft.com/directx/dxr-1-1/) on the Direct queue.
Existing compute pipelines can return the two required records without a shader table, ray tracing
state object or separate hit shaders. Keep the current `cs_6_6` profile. Hardware traversal still
requires scene builds, memory and synchronization. Measure these costs separately.

## 1. Device support and selection

The [device probe](../../engine/source/render/source/interface/d3d12/d3d12renderdevice.cpp)
records capability separately from [backend creation](../../engine/source/render/source/interface/raytracing.cpp).
[Lighting](../../engine/source/render/source/passes/lighting/lighting.cpp) reads
`BOREAL_RAY_TRACING` once at startup. The
[selection policy](../../engine/source/render/source/interface/raytracingselection.hpp)
publishes the effective backend and reason to the log and debug UI. Software and Auto initialize
on first use. Strict DXR initializes at startup and stops if device support or pipeline creation fails.

- Report the queried tier, support for the engine shader profile and availability of the build
  interfaces (device 5 or later and Direct command list 4 or later). Require Tier ≥ 1.1 and SM ≥ 6.6.
  Handle failed queries explicitly. Preserve the adapter selection policy.
- Resolve a startup request once, before publishing [IRayTracing](../../engine/include/engine/render/interface/raytracing.h)
  to lighting clients. Keep the choice independent of the GI method, geometry LOD and quality preset.

| Startup request | Selection | Observable result |
|---|---|---|
| Software | Create Radeon Rays directly | No DXR scene allocations or DXR pipeline creation |
| Auto (v0.1.0 default) | Try DXR on eligible devices when both queries and the surface update pipeline are ready | Otherwise initialize software and log the reason once |
| DXR (strict validation) | Require an eligible device and all three pipelines | Explicit unsupported result or initialization failure, never a software measurement |

Software still needs its own device, shader and runtime support. If both backends fail, retain
the existing lighting fallback and report both failures. The selector must also cover the
[Diffuse Sky queue decision](../../engine/source/render/source/passes/lighting/diffuse/diffuseskypass.cpp).
Check the active backend before applying the optional `BOREAL_ASYNC_GI` override. A saved software
BVH mode must never route DXR queries to Compute in this version.

Keep the selected backend stable while lighting passes hold references. If scene preparation fails
later, suppress invalid traces, use the existing lighting fallback and retire partially submitted work.
Retry at a safe scene boundary. Backend replacement requires recreating dependents and resetting
history. Do not retain both hierarchies for ordinary rendering. Surface device loss separately.

**First check** — test the selector on CPU with failed queries, absent DXR, Tier 1.0, 1.1 and 1.2,
missing interfaces, a lower shader profile, any missing pipeline and failed software creation.
Confirm Auto startup without an override, explicit software selection and strict DXR in Showcase.

## 2. Build resources and ordering

The [D3D12 builder](../../engine/source/render/source/interface/d3d12/d3d12dxracceleration.cpp)
records native BLAS builds, TLAS builds and in-place transform updates on Direct. It is exercised
through a standalone test and the renderer when DXR is selected.

The [BLAS layout](../../engine/source/render/source/interface/d3d12/d3d12dxrblaslayout.hpp)
belongs to its arena. A recorded range is immutable and only its exact start may be referenced.
Discard the arena if the recording containing its builds is abandoned. Release a registered TLAS
before discarding its result buffer. A transform update keeps instance count, order, buffer IDs
and offsets fixed. A changed binding requires a replacement TLAS. Keep update scratch until the
last Direct fence. The scratch size comes from the original update-enabled prebuild query.

Use the central GPU resource manager, D3D12MA and `UniqueBuffer` for BLAS and TLAS storage.
Keep API-specific descriptors and build commands in the D3D12 backend.

| Resource | Ownership and state |
|---|---|
| BLAS results | Persistent while referenced by any active or in-flight TLAS. Keep aligned byte offsets into a scene allocation. |
| TLAS result | Persistent per scene. Create the acceleration-structure SRV with a null resource argument and the TLAS GPU address. |
| Vertex, index and instance inputs | GPU-readable in a state compatible with non-pixel shader reads. Keep uploads and temporary inputs through the consuming fence. |
| Scratch | UAV. Size from prebuild queries, reuse serially with a barrier. Retain or acquire update scratch for `updateTLAS`, which takes no scratch argument. |
| World surfaces and remaps | Reuse the scene's shader-readable tables and material indices. Keep them valid through the last shading submission. |

- Query [prebuild sizes](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device5-getraytracingaccelerationstructureprebuildinfo)
  with the actual layouts, counts and flags. Validate size arithmetic and ranges. Align result and scratch
  addresses to 256 bytes. Skip zero-byte scratch allocations.
- Create results in DEFAULT memory with UAV allowance and permanent
  `D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE`. Exclude them from normal transitions,
  promotion and decay, including the software builder's return to COMMON. Allow explicit UAV ordering
  without a UAV descriptor. Keep queue ownership and fence tracking in the resource tracker.
- Flush pending barriers before native builds. Order BLAS writes → TLAS build → traversal and
  previous traversal → in-place TLAS update → next traversal with UAV barriers. Also order reuse
  of overlapping scratch. Keep other UAV writes such as surface refreshes ordered before shading.
- Use `recordSubmission` and the last Direct fence before `releaseScene` and deferred destruction.
  Retire temporary build inputs separately. Include abandoned builds and scene replacement in tests.

**Check** — build one indexed opaque triangle and a TLAS with two instances. Inspect debug-layer
and GPU validation messages, then repeat with a transform update, scene replacement and shutdown.

## 3. Identical rays and hit records

[D3D12Dxr](../../engine/source/render/source/interface/d3d12/d3d12dxr.cpp) creates two compute pipelines from
[dxr_trace.hlsl](../../engine/shaders/raytracing/traversal/dxr_trace.hlsl) through the
[engine registry](../../engine/source/render/source/shaderpermutation.cpp). The visibility variant
uses `RAY_TRACE_ANY`. Both bind a TLAS root SRV and the existing ray and hit UAVs. Closest hit
also reads the instance and optional primitive remaps. The interface method selects the variant
independently of the lighting stage. Both backends share [range checks and graph access reporting](../../engine/source/render/source/interface/d3d12/d3d12raybatch.hpp).

| Contract | Implementation |
|---|---|
| Batch | Read and write element `first_ray + lane` for `lane < ray_count`. Reject invalid ranges before recording. Leave guard elements intact. |
| Ray | Preserve the 32-byte ray, direction and parametric interval. Write `kRayTracingMiss` for inactive slots (`max_t <= 0`). Skip empty dispatches. |
| Visibility | Opaque triangles, both faces, accept the first hit. Write a 4-byte instance index or miss. Compare blocker presence since traversal order can differ. |
| Closest | Finish traversal. Map committed instance index, local primitive and triangle barycentrics into the existing 16-byte hit. |
| Statistics | `second_ray_count` labels the batch tail. Keep optional CSM counters relative to the batch prefix. Count active rays and hits per stage. |

Use `CommittedInstanceIndex()` in TLAS descriptor order, independent of application-defined instance IDs.
One indexed geometry per BLAS keeps primitive indices local. Apply
[remapSceneHit](../../engine/shaders/raytracing/ray_hit_remap.hlsli) exactly once, including the
mirrored UV swap. For a mapped scene hit, store instance zero and the global surface triangle.
Preserve the current [interpolation and facing rules](../../engine/shaders/raytracing/ray_surface.hlsli).
Only the miss sentinel is meaningful on a miss.

**Check** — the [standalone query test](../../engine/tests/render/README.md#dxr-inline-query-check)
checks expected results on CPU by default. With `--gpu` it compares both backends with the same
input bytes, first visibility, then closest. It includes 1,027 rays at offset 3, guard slots,
inactive slots, mixed stages, partial CSM reuse, clipped intervals, both faces and mirrored instances.
Require identical visibility, miss state and global primitive on unambiguous rays. Start with absolute
UV tolerance `1e-5`. Report shared edges, coplanar ties and interval-boundary cases separately.

## 4. Integrate the scene and motion

[RayTracingScene](../../engine/source/render/source/raytracing/raytracingscene.cpp) selects native instancing
when the backend reports a nonzero `native_blas_alignment`. The [builder](../../engine/source/render/source/raytracing/raytracingbuilder.cpp)
retains the BLAS buffer and instance offsets with the TLAS until the last Direct fence. Software
scheduling and BVH optimization interfaces remain unset for DXR. Native [geometry extraction](../../engine/source/render/source/raytracing/raytracinggeometry.cpp)
bypasses spatial partitioning. The [shared surface update](../../engine/source/render/source/interface/d3d12/d3d12raysurfaceupdate.cpp)
records the same compute pipeline for both backends. During a refit, local BLAS references and
triangle remaps stay fixed. A winding change or a scale that may change the filtered triangle set
requires rebuilding the hierarchy. Surface uploads can follow an earlier sky-only build, including
the first frame with motion. Filter native primitives from local edges in both paths. Retire a
superseded scene on a failed snapshot replacement, keeping the failed revision eligible for retry.

- Build local BLAS for all eligible opaque meshes, including static singletons. Preserve effective
  LOD, filtered indices, local winding and transform validity checks. Share by mesh identity, data
  generation, effective LOD and filtered index sequence. Skip software spatial splitting and packing.
- Emit [instance descriptors](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_raytracing_instance_desc)
  in hit-remap order with row-major 3 × 4 transforms, mask `0xff` and the BLAS address plus offset.
  Check instance limits. Preserve surface offsets for shading. Do not copy software BVH nodes.
- Build the initial TLAS with `ALLOW_UPDATE`. For changed rigid transforms keep BLAS stable, refresh
  instance descriptors and use `PERFORM_UPDATE` with compatible flags, counts and update scratch.
  Follow the [update rules](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_raytracing_acceleration_structure_build_flags).
  Generalize the existing [surface update](../../engine/shaders/raytracing/bvh/radeon_surface_update.hlsl)
  so both backends refresh world positions, normals, tangents and materials before hit shading.
- Skip unchanged transforms. Advance scene version for motion while preserving history version.
  Rebuild affected geometry and mappings on topology, LOD, membership or handedness changes.
  Invalidate incompatible history, clear empty scenes and test late creation of material tables.

**Checks** — [CPU geometry](../../engine/tests/render/README.md#dxr-scene-geometry-check) covers mesh
sharing, topology and material extraction. The [GPU fixture](../../engine/tests/render/README.md#dxr-inline-query-check)
compares moved hits and world surfaces with a fresh build. It includes a transform submitted without
waiting for the previous build, an empty scene and replacement. Validate the equivalent Editor path too.

## 5. Acceptance in the renderer

1. Keep all existing clients on the selected scene, including Diffuse Sky, paired primary queries,
   shadow visibility and subsequent diffuse and specular bounces. Verify one diffuse hit with the
   ceiling light in `cornell_box_spheres` and a contributing surface outside the viewport.
2. Run [lighting switches and late fallback](../../engine/tests/render/README.md#tracing-cache-check)
   and the [scene route](../../engine/tests/render/README.md#scene-transition-check) across Intel
   Sponza, Village and many_lights. Require correct readbacks, stable histories on motion, proper
   resets on replacement and no D3D12 validation or lifetime warnings. With `BOREAL_ASYNC_GI=1`
   and the shared wide software mode saved, verify that DXR work stays on Direct.
3. Match camera, seed, resolution, ray budget, LOD, decals, sky, lights, exposure and history warm-up
   on all four Sponza views. Compare linear raw and resolved HDR, then motion. Investigate mean
   luminance differences ≥ 5% per region. Inspect local leaks, edge errors and flicker independently.
   Use Cycles to diagnose shared lighting errors. Never waive a hit mismatch on brightness grounds.
4. Replace hardcoded backend names in [diagnostics](../../engine/source/engine/source/debug/raytracing.cpp).
   Show request, active backend, reason, tier, instance counts, AS result and scratch bytes, per-stage
   active rays and hits. Hide software-only controls and unavailable node counters. Report build,
   update, traversal, total lighting and full frame GPU time separately.
5. Check Debug, Release and packaged Deploy with software and DXR. Exercise Auto fallback with
   injected failures and on an unsupported adapter when available. Choose the shipping default
   only after comparing image quality, peak memory and frame times. Keep the
   [1080p release check](094-30-fps.md) and [preset calibration](095-graphics-presets.md) separate.

## Completed work and verification

- **Inspected** — factory, device flags, scene, builder, hit remapping and software tests at
  `d5e5ed6` with local polish changes. Reviewed the [DXR specification](https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html)
  and [build descriptor requirements](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_build_raytracing_acceleration_structure_desc).
- **Passed, device probe only** — standalone x64 MSVC C++20 with Windows SDK 10.0.28000.0,
  `d3d12.lib` and `dxgi.lib`. First high-performance hardware adapter, RTX 3070 Ti Laptop,
  driver 621.24. Created `ID3D12Device9` at FL 12.0 and a Direct `ID3D12GraphicsCommandList4`.
  OPTIONS5 reported Tier 1.2. The SM 6.6 request succeeded. WARP reported Tier 1.1 on this PC,
  so it cannot substitute for a negative capability test.
- **Passed, prebuild queries only** — one opaque indexed triangle (three float3 vertices,
  three uint32 indices, prefer fast trace) returned 2,560 B maximum result and 512 B scratch.
  Two TLAS instances with updates enabled returned 2,304 B maximum result, 640 B build scratch
  and 256 B update scratch. These are size estimates for the probe inputs.
- **Passed, CPU** — the [selection check](../../engine/tests/render/README.md#ray-tracing-backend-selection)
  on top of `102218c` passed with Debug, Release and Deploy defines. Simulated factories cover strict
  selection, missing pipelines, failed support queries and software failure. The lighting plan check
  also passed with Release and Deploy defines.
- **Passed, stage 1 startup before native integration** — x64 Debug and Release Showcase on the RTX 3070 Ti Laptop, isolated
  `motion_vectors` settings at 640 × 360. With `BOREAL_RAY_TRACING` unset or set to `software`,
  Radeon Rays built one shared BLAS with three instances. `auto` reported the missing DXR backend
  once and selected Radeon Rays. Strict `dxr` and an invalid value both exited with code 1 before
  scene loading. With an isolated copy missing `boreal-radeonrays.dll`, `auto` reported both
  failures, loaded the scene and closed normally. These were process and log checks, without visual
  inspection of the UI or rendered output.
- **Build notes** — used `samples/borealshowcase/BorealShowcase.slnx`. An incremental Debug link
  retained an older failure message despite updated libraries. Re-linking with `/p:LinkIncremental=false`
  disabled Edit and Continue for the check (LNK4075). Verified both final executables and repeated
  the startup checks. The Deploy `engine\engine` target built, without packaging or running Deploy.
- **Passed, build and CPU** — x64 Debug and Release Showcase built. The
  [layout check](../../engine/tests/render/README.md#dxr-acceleration-structure-checks) passed
  without creating a device. It covers overlap, unbuilt offsets, 64-bit addresses, instance ID
  limits, transform packing and binding identity. The standalone validation executable linked
  against the Release engine library.
- **Passed, inline query build and CPU** — x64 Release Showcase and both standalone checks linked.
  The DXR, acceleration, Radeon Rays and counter translation units also compiled with Debug and
  Deploy defines. DXC compiled both `cs_6_6` queries and the statistics shader with warnings as errors.
  ShaderMake built all 240 stages. The cooked registry check verified 207 Deploy IDs. The batch layout
  checks passed. CPU triangle intersections matched the expected 512 hits and 512 misses. Three
  ambiguous cases remain diagnostic only.
- **Passed, stage 4 build and CPU** — the x64 Release Showcase solution linked with the native
  scene factory and Debug Menu changes. MSVC syntax checks covered the tracing implementation
  with Debug and Deploy defines. The selection test passed with all three defines and the
  lighting plan passed with Release and Deploy. The CPU geometry test covered singleton and
  shared BLAS, mirrored remaps, filtered triangles under scale, LOD fallback and late materials.
  The CPU layout and query checks passed again. The scene motion comparison compiled inside
  the query executable. Neither application nor GPU mode was launched for this step.
- **Passed, CPU motion regressions** — before the fix, moving the fixture by 4,096 units dropped
  one of two triangles and a 45-degree rotation with a repeated index requested a rebuild. The
  Release geometry check now retains both triangles, preserves late material IDs and allows the
  rotation to refit. The [retirement check](../../engine/tests/render/submissionretirementcheck.cpp)
  passed with simulated Direct fences across 32 replacements.
- **Passed, Release GPU validation on the same laptop** — native BLAS/TLAS build, abandoned
  recording, refit, replacement and scratch retirement passed with the D3D12 debug layer and
  GPU-based validation. The query fixture matched the CPU expectations and Radeon Rays for
  all 1,024 unambiguous rays (512 hits and 512 misses, visibility, primitive and barycentrics).
  Shared-edge and coplanar diagnostics agreed. At exactly `t == TMax`, software hit primitive 10
  and DXR missed. Keep this boundary case separate. The moving scene test passed including
  combined refit and first surface upload, mirrored instances, winding changes, retry and cleanup.
- **Passed, [renderer checks](../../engine/tests/render/README.md#dxr-renderer-checks)** — offscreen
  Release tracing switches, late fallback, cache retirement and primary batches. Strict software
  and Auto passed the switches too. Auto chose DXR. With `BOREAL_ASYNC_GI=1` the checked DXR
  lighting nodes stayed on Direct. The debug layer reported no errors on the 1920 × 1080 route
  Intel Sponza → Village → many_lights → Intel Sponza. Each scene reset TAA on entry and
  reused it on frames two and three. The dynamic route also passed, including previews and
  pixel inspection. Full-resolution routes used the debug layer without GPU-based validation.

### Lighting comparison on the same adapter

A local Release harness read back the linear signals through additional graph consumers. Each
backend used the same four Intel Sponza cameras, frame indices, LOD0, decals, sky, sun, 0 EV,
1920 × 1080, one ray per signal, two surface hits, Full BRDF, both caches, REBLUR and TAA.
SSR and async GI were off. After 64 warm-up frames, 96 motion frames and 32 settled frames,
average the last 16 in linear Rec.709 luminance before tone mapping. Compare means over 4 × 4
blocks. Normalized MAE is the mean absolute block difference divided by mean software luminance.
For the local threshold only, divide by `max(Ysoftware, 0.001)`.

| View | Mean HDR change vs software | Normalized MAE | Blocks differing by ≥ 5% |
|---|---:|---:|---:|
| Balcony | +0.0243% | 0.0863% | 3.211% |
| Courtyard | +0.0025% | 0.0511% | 0.095% |
| Arcade | +0.0041% | 0.0254% | 0.082% |
| Columns | −0.0011% | 0.0399% | 0.048% |

All 19 distinct [static regions](../research/software-tracing-budget/reblur-regions.csv) stayed
below 5% in resolved HDR (maximum 2.012%), diffuse (3.170%) and specular (3.430%).
Three balcony regions sampled at frame 88 reached 3.297% in HDR. Across 52 motion samples,
the largest full-frame mean difference was 0.064%. Sparse samples cannot rule out flicker.
A separate 640 × 360 `cornell_box_spheres` check with an explicit HDR environment gave +0.083%
mean HDR change. It did not isolate the ceiling light or off-screen contribution.

Raw diffuse exceeded 5% in one static region and raw specular in two (largest differences
−9.48% and +9.98%). Repeating DXR alone produced just 0.0023% of balcony HDR blocks above
threshold. Two triangles in `ceiling_2ndfloor_arch_stone_wall_01` collapse after FP32 world
translation in software, while native local geometry preserves them. This shifts subsequent
primitive IDs. The [sky cache](../../engine/shaders/lighting/diffuse/sky_bounce_cache.hlsli)
hashes the primitive, affecting [bounce directions](../../engine/shaders/lighting/indirect/bounce_lighting.hlsli).

A test-only DXR build with the same 3,738,846 triangles as software instead of 3,738,848
reduced the worst static raw diffuse and specular differences to 0.107% and 0.391%.
Balcony HDR blocks over threshold fell from 3.211% to 0.152%. On the turn near the right
wall, single-frame raw specular changed from −28.96% to +0.37% versus software. Resolved HDR
there went from +2.87% to +0.32%. Geometry and numbering changed
together, so the control does not isolate a single cache. Keep local filtering for stable motion.
Test stable sampling keys independently of compact indices before changing either backend.

### GPU timing comparison on 2026-12-30

The [offscreen benchmark](../../engine/tests/render/README.md#dxr-timing-comparison) used the
same Intel Sponza settings and view sequence as the linear comparison above. The scene and
lights stayed fixed. Release x64 on the RTX 3070 Ti Laptop used the Direct queue, no target
copies, no ray counters and no GPU validation. The engine's calibrated list timestamps cover
the Render Graph from the earliest list start to the latest list end. This excludes presentation,
CPU work before submission and the separate initial build list. No FPS limiter was active.

Four fresh processes ran DXR, software, software, DXR. Each view contributed 96 motion and
96 static frames per run, excluding 64 warm-up and 32 settling frames. Values below pool
1,536 frames per backend. Durations are in milliseconds. Each median and p95 is computed
from individual frames, including all outliers.

| View | Radeon Rays median | DXR median | DXR p95 | DXR frames above 33.33 ms |
|---|---:|---:|---:|---:|
| Balcony | 75.84 | 31.72 | 32.94 | 9 / 384 |
| Courtyard | 88.23 | 37.36 | 39.82 | 384 / 384 |
| Arcade | 86.89 | 37.16 | 39.09 | 384 / 384 |
| Columns | 90.01 | 37.61 | 39.73 | 384 / 384 |
| All views | 86.82 | 36.27 | 39.66 | 1,161 / 1,536 |

The graph median fell 58.2% (2.39× speedup). For static frames it fell from 88.64 to
36.29 ms and for camera motion from 85.75 to 36.26 ms. The first pair measured 87.96
and 35.46 ms. The repeat measured 86.07 and 38.71 ms (2.22×). GPU temperature reached
87 °C and the driver reported thermal slowdown during the sequence. Clocks were not
locked. Use the repeat to estimate sustained cost. The DXR repeat p95 of 39.75 ms exceeds
the 30 FPS budget by 6.42 ms before presentation.

| GPU scope, median ms | Radeon Rays | DXR |
|---|---:|---:|
| All backend trace calls, including any software compaction | 57.39 | 7.59 |
| Shared sky and diffuse primary | 12.92 | 1.93 |
| Specular primary | 12.31 | 1.58 |
| Diffuse continuation closest hit | 12.11 | 1.01 |
| Specular continuation closest hit | 10.95 | 0.85 |
| Indirect diffuse and sky lists, including their trace calls | 44.65 | 17.87 |
| Indirect specular lists, including their trace calls and composite | 39.01 | 15.24 |
| Both indirect groups plus deferred lighting | 83.96 | 33.49 |
| Generate bounce rays plus shade and generate, both signals | 10.40 | 10.16 |
| Sky, diffuse and specular filter lists including sky resampling | 7.39 | 7.19 |
| Frame excluding backend trace calls | 29.31 | 28.74 |

Rows overlap. For each frame the trace total includes only the ten `RT …` scopes,
including terminal sky visibility and sun queries. The cost outside those scopes now
dominates. The next comparison isolates work in the continuation generators and primary shading.

| Allocator snapshots, MiB | Radeon Rays | DXR |
|---|---:|---:|
| BVH after compaction, including remaps | 196.94 | 250.75 |
| Build scratch requirement | 12.00 | 1.75 |
| All DEFAULT allocations at first frame submission | 4,175.68 | 3,577.86 |
| All DEFAULT allocations after warm-up | 3,584.86 | 3,574.74 |
| Reserved DEFAULT blocks after warm-up | 3,675.63 | 3,623.63 |

The software path used 11 spatial clusters and DXR used 401 native instances. BVH bytes
are already included in DEFAULT allocations. These samples can miss transient peaks.
The separate initial build lists including surface upload measured 225.34 and 290.26 ms
for software, 270.94 and 141.08 ms for DXR. Two samples are insufficient to rank build speed.
Camera motion alone did not require a TLAS update.

### Bounce shading and decal grid

The [grid builder](../../engine/source/render/source/passes/geometry/meshdecalgrid.cpp)
tests whole cells against the decal depth interval and barycentric half-spaces. The 25 cm
cell size, sorted layers and oversized triangle list stay unchanged. Intel Sponza still
has 8,138 decal triangles. Occupied cells fell from 17,147 to 16,620 and triangle references
from 72,702 to 56,147 (−22.8%). All 626 scene queries matched exhaustive projection.
The [fixture](../../engine/tests/render/meshdecalcheck.cpp) also checks a tilted triangle
at the front and back limits of its prism.

[Primary shading](../../engine/shaders/lighting/indirect/primary_lighting.hlsli) can return
the weighted radiance for a private Full BRDF continuation with no visible direct light.
Unlit reflections and deferred cosine weights still require the local material. The
[generator](../../engine/shaders/lighting/indirect/ray_generation.hlsl) skips the sample
code store for reflections. Both backends use these changes.

Repeated the offscreen DXR benchmark above in original, updated, updated, original order,
with fresh processes and cooldown intervals. Each version contributed 1,536 measured frames.
Medians below use per-frame GPU durations in milliseconds. The three-stage sum is computed
before taking the median. Clock speeds varied between runs.

| GPU scope | Original | Updated | Change |
|---|---:|---:|---:|
| Generate bounce rays | 5.71 | 5.60 | -0.11 |
| Shade and generate bounce rays | 4.22 | 4.14 | -0.08 |
| Shade hits | 2.78 | 2.58 | -0.20 |
| Three stages combined | 12.67 | 12.31 | -0.36 |
| Render Graph | 35.66 | 35.32 | -0.34 |

| View | GPU graph before | GPU graph after | Change | Updated p95 | Largest static HDR region change |
|---|---:|---:|---:|---:|---:|
| Balcony | 31.69 | 31.21 | -0.48 | 32.30 | 0.078% |
| Courtyard | 37.17 | 36.72 | -0.44 | 37.72 | 0.016% |
| Arcade | 35.44 | 35.07 | -0.37 | 35.66 | 0.043% |
| Columns | 35.93 | 35.57 | -0.36 | 36.59 | 0.017% |

Most of the primary shading gain came from reflections. Specular Shade hits dropped from
1.038 to 0.841 ms, while diffuse stayed at 1.739 and 1.738 ms. The two generators combined
still took 9.73 ms per frame. The ten trace zones together took 7.58 ms and the three filter
lists together took 7.12 ms. These are separate per-frame medians.

The per-run medians of the three stages were 12.62, 12.28, 12.33 and 12.73 ms.
The median graph time fell 0.34 ms overall. Its p95 changed from 38.33 to 37.35 ms.
Only the balcony met the 33.33 ms target across all measured frames. This test excludes
presentation and does not establish a sustained fullscreen frame rate.

A separate linear comparison against the original DXR output used the same block luminance
measurements as above. All 19 static regions stayed within 0.08% in HDR. The largest of
three balcony differences at frame 88 was 0.48% near the parapet. Across 52 motion samples,
the largest full-frame mean change was 0.0081% or less. These checks cover sampled luminance.
They do not establish pixel identity, color accuracy or continuous motion stability.

The same comparison on Radeon Rays gave a maximum absolute HDR region change of
0.095% in static views and 0.314% at the balcony turn. Each backend was compared with
its own baseline. On `cornell_box_spheres` without the Sponza decal layers, 16 settled
640 × 360 frames with an explicit HDR environment showed a mean HDR change below 0.07%
for both backends. The brightest 1% of baseline specular blocks changed by less than
0.02% in aggregate. The highlight check includes all sources.

Release Showcase built. ShaderMake completed 240 compile tasks and packed 207 variants.
The 1080p offscreen scene transition check passed with the D3D12 debug layer on both
DXR and Radeon Rays through Intel Sponza, Village Street, Many Lights and back to
Intel Sponza. This used CPU validation only.

### NRD stage timings and depth guides

A [profiling switch](../../engine/tests/render/README.md#nrd-stage-timings-and-view-depth)
adds GPU child zones for input packing and individual NRD dispatches. A separate
instrumented 1080p run on the four DXR views identified these costs in 768 measured
frames. The medians below are diagnostic. Extra timestamp boundaries affect recording.

| Filter | Median ms | Main contributors in ms |
|---|---:|---|
| REBLUR Specular | 2.94 | Temporal accumulation 0.75, pre-pass 0.44, blur and post-blur 0.37 each |
| REBLUR Diffuse | 1.88 | Pre-pass 0.31, temporal accumulation 0.30, blur and post-blur 0.28 each |
| RELAX Sky | 1.81 | Three A-trous iterations about 0.25 each, history clamping 0.36, temporal accumulation 0.30 |

Sky resampling is outside the RELAX zone. Pack inputs is inside each filter.
Keep the existing quality settings. Disabling both REBLUR pre-passes changed one
HDR region by 21.8%. Removing the 3 × 3 specular hit-distance reconstruction
would skip a 0.17 ms stage but changed one reflection region by 12.0%. Two sky
A-trous iterations instead of three raised the mean static sky fluctuation from
3.83% to 6.35%. These were isolated trials using temporary test binaries.

The retained changes reuse consecutive uploads of matching NRD constants and use
[R16F view depth](../../docs/rendering.md#tracing-scratch-and-history) for sky, diffuse and specular
when twice the far distance fits. XeGTAO retains R32F. Its RELAX fallback used to
allocate textures even when traced sky suppressed every AO dispatch. It now prepares
the denoiser only when the graph executes that pass. Switching back to traced sky
allows the existing idle retirement policy to release the AO history.

Release x64 passed the 1080p depth and dynamic scene checks with the D3D12 debug
layer on both DXR and Radeon Rays. Three active depth guides took 12.75 MiB at a
far plane of 10,000 and 32,752 units. At 32,753 units they took 25.31 MiB, returning
to 12.75 MiB at 10,000. The test also exercised irradiance fallback, idle AO
retirement and an explicit AO preview.

The DXR comparison against the previous optimized build covered 19 settled regions
and three at the balcony turn. The largest absolute mean luminance change before
tone mapping was 0.47% near the parapet. The largest normalized mean absolute HDR
difference across 52 motion samples was 0.177%. For each static view, the mean
temporal standard deviation of 4 × 4 pixel blocks was divided by the mean luminance
over 16 frames. The four-view average was 2.747% in both builds. This sampling does
not measure every frame or chromatic changes.

For the regular timing comparison the extra zones were disabled. Four fresh
processes ran the previous bounce optimization, the new integration twice and
the previous optimization again. All runs used the offscreen benchmark above.
The first 64 frames and 32 settling frames in each view were excluded. Each
configuration contributed 1,536 frames. The table shows medians in milliseconds.
The filters column includes sky resampling.

| View | GPU before | GPU after | Filters before | Filters after | GPU p95 before | GPU p95 after |
|---|---:|---:|---:|---:|---:|---:|
| Balcony | 31.40 | 31.48 | 7.07 | 7.02 | 32.48 | 32.90 |
| Courtyard | 36.78 | 36.59 | 7.17 | 7.01 | 38.89 | 37.17 |
| Arcade | 36.35 | 35.47 | 7.48 | 7.18 | 40.91 | 37.22 |
| Columns | 37.01 | 36.93 | 7.53 | 7.40 | 44.76 | 40.15 |
| All | 35.92 | 36.10 | 7.16 | 7.07 | 41.64 | 40.01 |

After warm-up, GPU allocator live bytes dropped from 3,574.68 to 3,412.29 MiB
and reserved blocks from 3,623.63 to 3,431.63 MiB. The 162.39 MiB reduction
in live allocations includes 12.56 MiB from the three depth guides and 149.82
MiB from the inactive XeGTAO filter. The reduction in reserved space depends
on allocator block boundaries. These are steady-state samples, not peaks.
An AO preview or a frame requiring the fallback can still allocate that pool.

The GPU clock varied with temperature. At more than 75% utilization, the median
sampled graphics clocks in run order were 1,425, 1,395, 1,312 and 1,275 MHz.
Graph medians were 35.06, 35.16, 36.78 and 38.68 ms in the same order. The
pooled filter difference is small relative to this drift. There is no demonstrated
whole-frame speedup. In both builds 1,152 of 1,536 frames exceeded 33.33 ms.
Only the balcony stayed within budget throughout. Keep these changes for their
memory savings. The next GPU target is still the two bounce generation stages.

The dynamic scene route also passed on both tracing backends from an isolated
directory without `NRD.dll`. The expected sky, GI and specular fallback warnings
appeared. This verifies the route, not image parity with NRD.

### DXR and software after NRD changes

Repeated the [offscreen route](../../engine/tests/render/README.md#dxr-timing-comparison) on
the RTX 3070 Ti Laptop using the same Release executable, one fresh process per
backend. Software ran first. DXR ran after a cooldown. Each backend contributed
768 measured frames with the same two Full BRDF hits, caches, 1080p buffers,
motion and stationary windows. Child NRD timestamps were disabled. Values are
in milliseconds from the first graph list start to the last list end. They exclude
initial acceleration structure build, CPU work before submission and presentation.

| View | Radeon Rays | DXR | Speedup | DXR p95 | DXR over 33.33 ms |
|---|---:|---:|---:|---:|---:|
| Balcony | 75.37 | 31.13 | 2.42× | 32.00 | 0 / 192 |
| Courtyard | 85.27 | 36.45 | 2.34× | 36.94 | 192 / 192 |
| Arcade | 83.60 | 34.94 | 2.39× | 35.57 | 192 / 192 |
| Columns | 85.56 | 35.82 | 2.39× | 36.90 | 192 / 192 |
| All | 83.64 | 35.24 | 2.37× | 36.85 | 576 / 768 |

The graph median fell by 48.40 ms (57.9%). The graph p95 fell from 87.58 to 36.85 ms.
The ten trace scopes including internal compaction took 55.58 ms on Radeon Rays
and 7.59 ms on DXR (7.33×). Time outside those scopes was 28.13 and 27.64 ms.
The two continuation generation stages took 9.89 and 9.72 ms. Sky, diffuse and
specular filtering took 7.12 and 7.00 ms. These are medians of separate per-frame
totals and need not add up to the frame median.

Steady GPU allocations were 3,422.41 MiB for software and 3,412.29 MiB for DXR.
The compacted structures occupied 196.94 and 250.75 MiB respectively. The two
backends still differ by two accepted triangles as described in the lighting
comparison. Clocks varied with temperature. Treat this single pair as a check
against the earlier four runs, not a measure of a small change between revisions.

### Continuation experiments

Two temporary builds tested the cost of the continuation shaders on the same
four DXR views. Neither change is enabled in the engine.

- A single-layer decal lookup cannot assume a unique layer in 290 of the 16,620 occupied
  Sponza cells, which reference more than one layer. The full lookup also has to
  merge oversized triangles on other scenes. Keep the existing ordered search.
- The second variant interpolated the cache owner's position with the requesting
  hit's triangle basis after matching the instance and primitive. Diffuse followers
  also skipped direction sampling when the owner supplied their radiance. DXC emitted
  three fewer raw buffer load instructions in each of the cached BRDF generation,
  continuation and diffuse primary shading variants. The two generators took 9.73 ms
  in the separate control run and 10.24 ms in this experiment. Median loaded GPU clocks
  differed (1,410 versus 1,365 MHz), so this does not establish a regression or a gain.
  Across 22 regions the largest absolute mean HDR change versus the current DXR
  build was 0.152%. The test covered sampled luminance before tone mapping.

### Dense mesh decal cells

The [builder](../../engine/source/render/source/passes/geometry/meshdecalgrid.cpp)
tests the third barycentric edge using a single plane. It accounts for rounding
in both GPU dot products. The coarse 25 cm grid covers 16,527 occupied cells
on Intel Sponza. Among these, 1,244 cells with more than eight local triangles
split into 4 × 4 × 4 subcells. The [lookup](../../engine/shaders/geometry/mesh_decal_query.hlsli)
uses two offsets in the existing reference buffer for a split cell. Sparse
lookups still go directly to a sorted list. Both raster and ray hits merge
the same oversized prefix with the local list. No ray or material settings changed.

- The longest local list fell from 61 to 29 triangles. The reference buffer
  grew from 224,588 to 1,084,128 bytes, including 80,860 offsets. Steady
  live allocations increased by approximately 0.81 MiB.
- A temporary CPU timer measured 13 ms for the tighter flat grid and 28 ms
  with subdivision at nine triangles. These are individual builds during
  scene preparation. A changed decal transform can trigger this work again.
  Splitting at five triangles required 474,044 words instead of 271,032
  and did not improve the generator times relative to the tracing scopes.
- The [CPU fixture](../../engine/tests/render/meshdecalcheck.cpp) passed all
  626 scene queries against exhaustive projection. Synthetic checks cover
  sorted layers, shared edges, negative coordinates, both ends of a subcell
  directory and an empty local list with an oversized decal.
- A separate 100 m triangle exposed a missed hit across a cell boundary.
  The initial bounds now include the width of the barycentric tolerance.
  The original query missed a projection 0.7 mm past the edge. The new
  fixture matches exhaustive projection. This CPU fix followed the GPU
  captures. A byte comparison confirmed identical cells, triangles and
  reference buffers for Sponza before and after the boundary fix.
- The Release shader path and ShaderMake cook passed. DXR captures on the
  same four views as the previous build compared 19 settled regions (16
  frames each) and three regions during the balcony turn. The largest
  absolute change in regional mean pre-tone HDR luminance was 0.388% near
  the parapet. The worst normalized mean absolute error across 52 moving
  samples was 0.048% on 4 × 4 pixel luminance averages. Across 12 full
  resolution RGB captures, the largest sum of absolute RGB errors divided
  by the sum of reference RGB was 0.034%.

Repeated the [1080p offscreen comparison](../../engine/tests/render/README.md#dxr-timing-comparison)
using Release, 0 EV, Full resolution, two BRDF hits, one diffuse ray per pixel,
SSR and SSGI off. The hardware samples used DXR explicitly. The software sample
used Radeon Rays explicitly. All used a fresh process, identical cameras, the same
two 96-frame measurement windows per view and disabled child NRD timestamps.

| Intel Sponza | DXR original | DXR subdivided | New DXR p95 | New DXR over 33.33 ms | Radeon Rays subdivided |
| --- | ---: | ---: | ---: | ---: | ---: |
| Balcony | 31.66 | 31.23 | 31.94 | 0 / 384 | 74.82 |
| Courtyard | 36.73 | 36.09 | 36.75 | 384 / 384 | 81.95 |
| Arcade | 35.12 | 34.43 | 35.20 | 384 / 384 | 85.65 |
| Columns | 35.50 | 34.75 | 36.03 | 384 / 384 | 87.35 |
| All | 35.33 | 34.59 | 36.40 | 1,152 / 1,536 | 84.45 |

Times are GPU graph medians in ms except for the p95 and count columns. They exclude
initial scene preparation and presentation. The DXR comparison used two runs per
build. A control that overlapped a linker process was discarded and repeated.
The laptop ran at variable clocks. The original, updated, updated and repeated
original runs had median loaded graphics clocks of 1,380, 1,365, 1,380 and 1,388 MHz.
Their respective graph medians were 35.38, 34.59, 34.60 and 35.27 ms.

The two generation stages together fell from 9.735 to 9.041 ms (7.13%). The actual
ray queries took 7.63 and 7.65 ms, including compaction. DXR took 26.93 ms outside
those scopes. Three views still exceeded 33.33 ms in every measured frame.

One additional run on Radeon Rays contributed 768 measured frames (1,365 MHz).
The software graph took 2.44× as long as the updated DXR graph. The ten trace scopes
took 56.54 ms on software and 7.65 ms on DXR (7.39×). The software and DXR
structures still differ by two accepted triangles. This single software run establishes a
cross-backend comparison. It cannot isolate the effect of subdivision on software.
Both backends passed the native dynamic test with graph controls, previews
and pixel inspection.

### BRDF generation and hit shading

The last measured baseline is the [dense decal grid](#dense-mesh-decal-cells).
The following candidate changes are common to DXR and Radeon Rays. They do
not change the ray budget, the traversal backend, the GGX proposal or the
default backend selection.

- Compile diffuse and specular BRDF generation separately. Only diffuse
  generation writes the per-ray cosine records. The cached reflection pass
  drops a logical 8,294,400-byte buffer at 1920 × 1080 with one sample per pixel.
  The reduction in peak GPU memory depends on transient resource reuse.
- Record the result of the four-slot diffuse search during generation. A
  follower reads the chosen owner's path and cosine sample in the later
  shading dispatch. Its direct visibility, material evaluation, view and
  BRDF weight remain private. A full table keeps the ray independent.
  An invalid owner clears the shared entry instead of exposing stale visibility.
- Keep a separate Lambert path. Local BRDF shading needs no owner or entry
  descriptor table. The publishing variant checks its own slot before
  writing the cache. Neither variant repeats the position and normal tests.
- Evaluate the GGX distribution and view masking once for the BRDF and
  the reflected direction PDF. The direct lighting call discards the PDF.

CPU validation used the [shared header](../../engine/tests/render/README.md#shared-shader-headers),
[permutation](../../engine/tests/render/README.md#shader-permutations) and
[cache dependency](../../engine/tests/render/README.md#tracing-cache-check) checks.
A separate CPU model compared the old search with the recorded owner for
1,960,000 generated cases, including wrapped probes, incompatible normals,
full tables, ray zero and invalid visibility. It found no selection or
publication mismatches. This model does not exercise concurrent GPU writes.

A second CPU check replayed the old and new claim, publication and query
logic with synthetic hits and prefilled cache entries. It varied the order
of slot attempts across 6,000 schedules of 193 rays each. Both versions
agreed on all 1,158,000 diffuse results and reflection queries, including
35,314 invalidations. Five deliberate faults in the test copy triggered
the expected failures. This checks the data flow under simulated atomic
ordering. The device checks below exercise the real barriers and lane scheduling.

ShaderMake built 246 stages and packed 213 Deploy variants. A second cook
isolating the common GGX calculation left 230 binaries byte-identical,
including all 12 deferred lighting and forward translucency variants.
A CPU port of both weight functions agreed on one million cases, including
opposed vectors, grazing angles and roughness limits.

The table counts static instructions in DXC output with mesh decals enabled
(`cs_6_6`, `-HV 2021`, `-O3`). The old generator served both signals.

| Shader | `rawBufferLoad` before → after | Conditional branches before → after |
| --- | ---: | ---: |
| Cached diffuse generation | 96 → 94 | 81 → 72 |
| Cached specular generation | 96 → 82 | 81 → 61 |
| Diffuse shading with publication | 105 → 91 | 114 → 103 |
| Local diffuse shading | 105 → 91 | 112 → 96 |

DXIL reflection verified the bindings of all 37 generation and hit-lighting
variants with their registered defines. Static counts do not measure executed
instructions, memory traffic or GPU time.

#### Budget from the previous DXR runs

The two baseline runs provided 384 frames per view. For each frame, sum
the two generation stages and primary hit shading across both signals.
The last column estimates the uniform reduction in that sum needed for
at least 365 of those 384 frames to fit within 1000/30 ms, holding all
other GPU work constant. It measures the gap before these changes.

| View | GPU graph p95 (ms) | Three stages, median (ms) | Required reduction |
| --- | ---: | ---: | ---: |
| Balcony | 31.94 | 10.18 | 0% |
| Courtyard | 36.75 | 12.25 | 27.6% |
| Arcade | 35.20 | 11.48 | 15.9% |
| Columns | 36.03 | 11.64 | 22.6% |

For each frame the required reduction is the graph time above budget
divided by the sum of those stages, floored at zero. Rank the results in
ascending order and take the 365th value. This offscreen calculation
excludes presentation and cannot establish sustained fullscreen pacing.

#### BRDF GPU validation

Release x64 on the RTX 3070 Ti Laptop used the [same four views](#lighting-comparison-on-the-same-adapter)
at 1080p with two Full BRDF hits, one ray per signal, both caches, mesh decals, no screen reuse and Direct only.
The [offline report](../../engine/tests/render/README.md#offline-timing-report) pooled two runs per configuration.
Each view contributed 192 moving and 192 stationary frames. Times are GPU graph milliseconds without Present.

| View | Previous DXR median | Updated DXR median | Updated p95 | Above 1000/30 ms | Updated Radeon Rays median |
| --- | ---: | ---: | ---: | ---: | ---: |
| Balcony | 30.37 | 30.01 | 30.88 | 0 / 384 | 73.76 |
| Courtyard | 35.37 | 34.92 | 35.35 | 384 / 384 | 83.68 |
| Arcade | 34.12 | 33.64 | 34.10 | 297 / 384 | 88.15 |
| Columns | 34.40 | 33.96 | 36.45 | 367 / 384 | 89.19 |
| All | 34.24 | 33.77 | 35.21 | 1,048 / 1,536 | 86.13 |

The DXR runs in original, updated, updated and original order measured 34.12, 33.68, 33.89
and 34.38 ms at median loaded clocks of 1,425, 1,425, 1,395 and 1,395 MHz. The pooled p95
fell from 35.82 to 35.21 ms. Generation across both signals went from 8.98 to 8.89 ms.
Primary shading fell from 2.50 to 2.08 ms, mostly in diffuse (1.68 to 1.25 ms).
The ten trace scopes took 7.52 and 7.57 ms. The two longer software runs measured 86.00
and 86.22 ms at 1,298 and 1,290 MHz. The pooled software graph took 2.55 times as long
as DXR. Its trace scopes took 58.48 ms, including compaction. These ratios include
thermal and power differences. They do not predict displayed FPS.

After warm-up, both DXR builds reported 3,413.10 MiB of live DEFAULT allocations.
Removing the logical cosine buffer left that total unchanged. Software reported
3,423.23 MiB. Static acceleration structures accounted for 250.75 MiB on DXR
and 196.94 MiB on software. These snapshots exclude allocations between samples.

Two [counter runs](../../engine/tests/render/README.md#ray-counts-on-the-timing-route)
checked the same 1,152 frame IDs per backend separately from timing. All submitted slots and
active primary counts matched. Of 20,736,000 slots per frame, DXR averaged 7,032,644 active
rays across the 768 measured frames. Software averaged 143 fewer, a 0.002% difference.
DXR resolved another 1,272,586 visibility requests through the sun cascades.

The largest absolute regional HDR change between DXR builds was 0.443% across 19 settled
regions and three at the turn. The maximum motion luminance error across 52 sampled images
was 0.069% normalized MAE. Across 12 full-resolution captures, normalized RGB MAE stayed
below 0.042%. Comparing the updated DXR and software paths gave at most 3.09% regional HDR,
4.25% diffuse and 3.59% specular differences. On the balcony, 3.28% of settled 4 × 4
blocks differed by at least 5%. Before denoising, four diffuse and five specular regions
crossed 5%. A single frame at the turn near the right wall reached −18.50% diffuse and
−28.96% specular, then +2.62% in resolved HDR. These samples cannot exclude temporal artifacts.

#### Motion and validation

A separate Release check promoted one surface to Movable before the first build. It rendered
16 stationary frames, 96 horizontal translations over two sine periods (0.1 m amplitude)
and eight stationary frames at 1080p. Each backend updated the TLAS exactly 96 times per scene.
No subsequent build appeared. The CPU zone includes recording and submission. The GPU zone
includes the surface update. Each row gives the median and p95 in ms. The test waited
for each submission and used the same fixed balcony camera for the refit workload in both scenes.

| Actor | Backend | CPU | GPU | AS with movement (MiB) | Highest sampled DEFAULT (MiB) |
| --- | --- | ---: | ---: | ---: | ---: |
| Sponza column | DXR | 0.149 / 0.304 | 0.035 / 0.155 | 250.81 | 3,416.23 |
| Sponza column | Software | 0.074 / 0.158 | 0.110 / 0.113 | 271.31 | 4,013.98 |
| Village lamp frame | DXR | 0.074 / 0.130 | 0.028 / 0.246 | 59.38 | 2,082.88 |
| Village lamp frame | Software | 0.047 / 0.091 | 0.065 / 0.066 | 64.19 | 2,306.75 |

The D3D12 query, cache, lighting switch, late fallback and 16-sample checks passed
with GPU validation. The 1,024 strict rays agreed. The latest run included 256 rays
whose interval limits are one floating-point step above or below the surface.
Their visibility and hit records matched. A separate diagnostic at the exact
end of the ray interval was blocked on software and missed on DXR. The edge and
coplanar diagnostics agreed. Both paths passed the native dynamic test and the
Sponza → Village → many_lights → Sponza route with the D3D12 debug layer.
The DXR route kept lighting on Direct with `BOREAL_ASYNC_GI=1`.

#### Stable bounce sampling

The two backends do not promise the same dense primitive number. On Sponza two triangles
collapse when the software representation transforms positions to FP32 world space.
Using a dense number as random input changed the bounce direction on unrelated surfaces.
The shading paths now seed the cached samples from a world cell and source vertex indices.
The lookup, primitive identity and write ownership still use their original keys. Reusing
a sample sequence across meshes does not make their lighting records interchangeable.

A second matched capture compared DXR against software. Each backend used its own
16-frame means on 19 settled regions and three single-frame regions at the turn.
Values below are the largest absolute relative differences of the region means.

| Signal | Dense primitive seed | Source vertex seed |
| --- | ---: | ---: |
| Raw diffuse | 18.50% | 0.26% |
| Resolved diffuse | 4.25% | 0.49% |
| Raw specular | 28.96% | 1.05% |
| Resolved specular | 3.59% | 1.08% |
| Combined HDR | 3.09% | 0.51% |

On the balcony the fraction of settled 4 × 4 blocks differing by at least 5% fell from
3.28% to 0.06%. With the stable seed the largest normalized luminance MAE across 52
motion captures was 0.225%. The largest full-resolution normalized RGB MAE was 0.133%
when rounded up. Changing the sequence within one backend moved individual raw region
means by up to 59.26%. In resolved HDR the maxima were 1.79% on DXR and 3.65% on
software when rounded up. Cross-backend agreement does not establish agreement with Cycles.

An independent DXR run in original, stable, stable and original order measured 1,536
frames per setting on the same Full route. Median / p95 graph time went from
33.65 / 35.00 to 33.77 / 35.12 ms. Tracing went from 7.50 to 7.55 ms at the median,
generation from 8.87 to 8.92 and primary shading from 2.07 to 2.08. Keep the change
for consistency. Three views still exceeded the throughput budget.

With the [fullscreen Half profile](../research/software-tracing-budget/release-pacing.md),
three software routes on Sponza delivered 42.04–43.51 FPS. One DXR control reached
76.76 FPS with a 13.09 ms median graph span, against 23.29–24.27 ms for software.
Use these results for native output with screen-space reuse on reflections. The Full
offscreen controls above use different grids and disable screen-space reuse.

### Isolated ceiling light

A private 640 × 360 readback test used `cornell_box_spheres` with the camera at
(0, 1.27, -2.6), vertical FOV 0.62 radians and only the ceiling point light at
(0, 2.43, 0), intensity 12. The second light, sun, sky, reflections, TAA and both
lighting caches were off. One primary diffuse sample evaluated one hit per pixel.
The test read rays, hit flags and linear GI Raw, taking every 31st pixel on frames
56–63. A lit sample had luminance above 0.000001. A matching CPU ray determined
the hit position for projection. The off-screen subset excludes a margin of 0.03
beyond the normalized screen edge.

| Backend | Active | Lit | Off-screen lit | Share of summed Y from off-screen hits | Mean Y |
|---|---:|---:|---:|---:|---:|
| DXR | 59,441 | 43,641 | 23,420 | 84.7813% | 0.57331618 |
| Radeon Rays | 59,441 | 43,641 | 23,420 | 84.7813% | 0.57331616 |

No lit sample corresponded to a miss in either the GPU flags or the CPU reference.
Setting the same light's RGB to zero produced no lit samples and zero mean on both
backends. These figures apply to the narrow view and selected path only. They do
not establish triangle identity at every edge or fidelity to a path-traced reference.

### Transition memory

The [scene transition test](../../engine/tests/render/scenetransitioncheck.cpp) ran
`--native-repeat` in x64 Release at 1920 × 1080 with D3D12 CPU validation. Each process
started in Intel Sponza, then switched to village_street, many_lights and Intel Sponza
three times. All 30 frame readbacks per run passed. The cache ended with three model
loads, seven model hits, 243 texture uploads and zero evictions.

| MiB on the RTX 3070 Ti Laptop | DXR | Radeon Rays |
|---|---:|---:|
| Sampled local peak, first Sponza | 3,482.75 | 4,169.91 |
| Highest local peak, Village | 4,158.08 | 4,677.80 |
| Highest local peak, many_lights | 4,275.36 | 4,416.63 |
| Highest local peak, return to Sponza | 4,666.24 | 5,289.72 |
| Final Sponza live DEFAULT allocations | 3,909.85 | 4,176.79 |
| Final UPLOAD allocations before trimming | 136.44 | 13.69 |
| Final UPLOAD allocations after trimming | 12.94 | 12.94 |

DXGI reported a 7,249 MiB local budget at the peaks. The sampler uses the device
adapter LUID and polls the process at roughly 5 ms intervals between activation
and the third readback. A shorter spike may go unseen. D3D12MA live allocation
bytes exclude free space in allocator blocks. UPLOAD is separate from local VRAM.

The hardware build uploads 401 BLAS inputs for Sponza. Each command list formerly
retained every regular 256 KiB upload page across recordings. A different list could
record each build, so the pool accumulated redundant pages. Collecting a completed
fence now leaves at most one shader-readable page per Direct or Compute list.
Copy lists keep none. All three return peaks remained within 0.02 MiB of each
other per backend after the change. The DXR final UPLOAD saving was 123.50 MiB.

### Startup failure diagnostics

The [startup checks](../../engine/tests/render/README.md#ray-tracing-backend-selection) passed
3,072 simulated combinations per configuration in x64 Debug, Release and Deploy. The test uses
the production [pipeline descriptions](../../engine/source/render/source/interface/d3d12/d3d12raypipelines.hpp).
Selection stops at the first missing pipeline and reports its name. Only Auto retries with
software. The renderer tests reject a strict DXR run if a later frame uses another backend.
DXC reflection matched the three layouts with optimizations disabled and at `-O3`.
In a private runtime copy on the laptop, compilation failed deliberately for each of
the visibility, closest-hit and surface-update pipelines in turn. Strict DXR stopped
and reported the expected stage in all three cases. Auto selected software with
the same reason and completed the 38-frame switch test each time. With healthy
shaders, Auto used DXR.

A private test executable selected the laptop's Intel Iris Xe by vendor ID without modifying
the shipping selection policy. The adapter reported Tier 0.0 and Shader Model 6.6.
Strict DXR stopped with the unsupported-device reason. Auto selected Radeon Rays with
the same reason and completed all 38 lighting frames under the D3D12 debug layer.
The forced shader failures do not simulate driver-internal faults.
The [startup regression](083-windows-validation.md#backend-selection-and-quality-checks)
repeated 11 cases in both Debug and Release after switching the default to Auto.

### Remaining checks

The [isolated Windows preview](083-windows-validation.md) opened and saved a project,
reopened it with strict DXR and ran both selected levels outside the checkout.
The preset route changed active GI and reflection grids and resized to 961 × 541.
It returned to the PBR scene at 1080p without a graph issue or D3D12 warning on
either backend. [Debug startup and input](083-windows-validation.md#debug-startup-and-input)
passed with Auto selecting DXR in Editor and Showcase. Repeat the route on the final revision
and verify the release settings on the target hardware when available.
The owner selected Auto for v0.1.0 on 31 December. Only the startup default changed.
Earlier runs that left the variable unset used the initial software default. Use
`BOREAL_RAY_TRACING=software` to reproduce them on a DXR-capable device.
