# 096 — DXR backend for IRayTracing

**2026-12-30 · Proposed design · Implementation pending**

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

The [device check](../../engine/source/render/source/interface/d3d12/d3d12renderdevice.cpp)
accepts Tier 1.0. The [factory](../../engine/source/render/source/interface/raytracing.cpp)
always creates Radeon Rays. Split device eligibility from backend readiness.

- Report the queried tier, support for the engine shader profile and availability of the build
  interfaces (device 5 or later and Direct command list 4 or later). Require Tier ≥ 1.1 and SM ≥ 6.6.
  Handle failed queries explicitly. Preserve the adapter selection policy.
- Resolve a startup request once, before publishing [IRayTracing](../../engine/include/engine/render/interface/raytracing.h)
  to lighting clients. Keep the choice independent of the GI method, geometry LOD and quality preset.

| Proposed request | Selection | Observable result |
|---|---|---|
| Software (initial default) | Create Radeon Rays directly | No DXR scene allocations or DXR pipeline creation |
| Auto | Try DXR on eligible devices when both compute pipelines are ready | Otherwise initialize software and log the reason once |
| DXR (strict validation) | Require an eligible device and both pipelines | Explicit unsupported result or initialization failure, never a software measurement |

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
missing interfaces, a lower shader profile, either missing pipeline and failed software creation.
Until DXR is implemented it always reports unavailable. Confirm unchanged default startup in Showcase.

## 2. Build resources and ordering

Add a dedicated acceleration-structure buffer usage to the central GPU resource manager. Use
D3D12MA and `UniqueBuffer`. Keep API-specific descriptors and build commands in the D3D12 backend.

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

Register visibility and closest-hit compute entries in the [engine shader registry](../../engine/source/render/source/shaderpermutation.cpp).
Bind the TLAS and remap tables as SRVs and keep ray and hit UAVs. Select the query by interface
method. A bounce stage can issue either kind of query.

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

**Check** — extract common checks from [radeonwidebvhcheck](../../engine/tests/render/radeonwidebvhcheck.cpp).
Make scheduling, software BVH tuning and state transitions conditional. Compare both backends with
the same input bytes, first visibility, then closest. Include 1,027 rays at offset 3, guard slots,
inactive slots, mixed stages, partial CSM reuse, clipped intervals, both faces and mirrored instances.
Require identical visibility, miss state and global primitive on unambiguous rays. Start with absolute
UV tolerance `1e-5`. Report shared edges, coplanar ties and interval-boundary cases separately.

## 4. Integrate the scene and motion

[RayTracingScene](../../engine/source/render/source/raytracing/raytracingscene.cpp) currently forces
flat geometry without `IBvhOptimization`. The [builder](../../engine/source/render/source/raytracing/raytracingbuilder.cpp)
ties instancing to the shared wide layout. The flat path only builds a BLAS. Add an explicit native
instance layout to the backend capabilities, separate from software BVH options. Make the scene,
builder and [geometry extraction](../../engine/source/render/source/raytracing/raytracinggeometry.cpp)
use the same decision. DXR needs a TLAS even with one instance. Leave optional software scheduling
and BVH optimization interfaces unset.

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

**Check** — translate, rotate, scale and mirror two instances of one mesh. Compare moved hits and world
surfaces with a fresh build. Confirm a rigid edit avoids BLAS rebuilds and a CPU walk over all triangles.
Test a transform while previous frames are in flight, an empty scene and rapid replacement.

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
- **Not run** — the probe submitted no GPU commands. The backend, parity and performance
  checks remain pending. Start with device reporting, factory selection and CPU tests in section 1.
