# 040 РІР‚вЂќ Cornell Box indirect lighting comparison

- Date 2026-12-07
- Status in progress
- Related work [Technology roadmap](../TechnologyRoadmap.md)
- Authorization user request to try the GI methods reviewed for Boreal

## Outcome and scope

Use `cornell_box_spheres` to compare baked, mixed, screen-space, light-space, world-space, and hardware ray-traced diffuse GI. External renderer experiments establish references. Boreal prototypes use the same test scene and share the comparison procedure.

## Comparison procedure

- Record the scene revision, renderer, adapter, camera, exposure, render resolution, light settings, and active GI method with each capture.
- Use the preset camera at 60Р’В° vertical FOV, 1920 Р“вЂ” 1080, 0 EV, a black environment, and the ceiling point source. Keep light settings, point-shadow behavior, materials, and postprocessing fixed within each pair.
- Save linear HDR with GI disabled and enabled. Compare the difference on the matte sphere, the floor, and both colored wall regions. Retain display previews for inspection.
- Rotate the camera to put a contributing wall outside the frame. Insert an occluder between a lit wall and the sphere. Record what each method does in both tests.
- Measure the entire GI path in Release, including setup or updates, tracing, filtering, and compositing. Report elapsed time and memory on the tested adapter. Offline render and bake durations have their own measurements.

## Experiments

| Experiment | Scope | Status |
|---|---|---|
| Direct control and Cycles references | Direct-only, one diffuse bounce, and multiple bounces with optional glossy reflections | Boreal direct and normal captures verified. Cycles one-bounce EXRs verified and multi-bounce reference rendered. |
| Baked GI | Runtime sampling of diffuse irradiance probes and a separate UV lightmap comparison. Test CPU and hardware-assisted baking where available. | EEVEE 7 Р“вЂ” 7 Р“вЂ” 7 baked probe volume verified. UV lightmaps pending. |
| Mixed GI | Baked indirect light with a moving direct light and receiver. Observe which lighting reacts and which needs a new bake. | EEVEE light move verified. Moving receiver pending. |
| SSGI / SSIL | Trace diffuse directions in camera depth, read opaque HDR, filter, and test temporal stability. | Fixed-camera, lateral camera, and off-screen wall tests complete. Moving occluder test pending. |
| RSM / LPV | Gather one bounce from a point-light capture. Evaluate volume propagation separately with an RSM as input. | Point-light RSM with software visibility compared with Cycles. LPV pending. |
| World-space software GI | Evaluate one-bounce lighting through the scene BVH and a runtime probe cache if off-screen lighting limits Hybrid quality. | Candidate for the software milestone. |
| Runtime hardware RT | Validate DXR visibility, build a one-bounce diffuse RTGI baseline, and add ReSTIR GI. | Planned after the software GI milestone. Cycles reference available. |

## Software GI milestone

Use the measurements from this milestone as the baseline for the next GI
implementation, the [Brixelizer GI diffuse prototype](045-brixelizer-gi.md).

Start with Hybrid SSGI/RSM and capture its current 1080p defaults in Release. Use Cornell Box at 0 EV, with one ceiling light and
100% point-shadow strength. Compare static HDR against the existing Cycles reference, then capture a lateral camera move, a contributing
wall leaving the viewport, a moving light and a moving occluder. Track visible flicker, light leaks and how long stale lighting persists.
Record median and P95 frame time and the entire GI cost. Check the budget in `many_lights` with its normal light set.

Use the measurements to select the smallest change that improves the remaining artifacts. If visibility of off-screen geometry is the
quality limit, prototype a software BVH closest-hit query and one diffuse bounce from automatically placed probes. Compare the probe
lighting and update cost against Hybrid before selecting the software runtime path.

The milestone is a documented 1080p software preset with stable indirect light during the camera and lighting tests and measured
headroom against the frame budget. Keep its captures and timings as the baseline for the DXR comparison.

### Radeon Rays D3D12 feasibility

The Radeon Rays 4.1 software path built and traced a BLAS and a two-instance TLAS on the Boreal D3D12 command list and queue
on an RTX 3070 Ti Laptop GPU. Six closest-hit rays matched the expected instances and misses, including a scaled instance and
finite ray intervals. The SDK was compiled in the test directory with one logging cast for compatibility with spdlog 1.15.3.

Building a second TLAS on the same context changed the closest hit in the first scene from instance 1 to instance 0. The SDK
reserves one descriptor per scene build and writes one per instance, causing overlapping ranges. A test-only correction sized
by instance count preserved the first result. An any-hit query also matched the expected visibility for the same six rays.
A runtime integration would need fence-safe range recycling and a strategy for transform changes, since the SDK scene API
exposes a build while Boreal can refit its TLAS.

Radeon Rays traces a separate array of rays. The D3D12 software path reserves 256 bytes of scratch per ray, in addition to a
32-byte ray and a 4-byte instance-only result. A dense 1920 Р“вЂ” 1080 Gather with 16 rays per pixel would need about 9.02 GiB per
light before compaction, excluding acceleration structures. Keep RSM on the existing inline traversal. Evaluate Radeon Rays
first on bounded closest-hit batches for the Cornell Box GI probe prototype and measure build cost, query cost, and memory.
The smoke runner and stock/patched logs are under `engine/build/checks/software-bvh-probe/`.

### Instanced Radeon Rays hierarchy

The optional `ray_tracing_instanced_bvh` setting uses local-space indexed mesh
BLASes and a shared scene TLAS for the existing diffuse, sky, specular and shadow
queries. The SDK build applies a retained per-scene descriptor heap patch and
advertises the patched ABI. Each live scene retains its heap until the direct
queue fence completes. The existing flat BVH is the default and fallback.
Closest hits are remapped to the existing world-space surface triangle order
including mirrored winding. Temporary BLAS position/index buffers and scratch
are reused across builds. An unchanged mesh BLAS is retained across scene
revisions when the source GPU buffers, LOD and filtered triangle indices match.
World-space shading data is still rebuilt on geometry changes.

Release validation on RTX 3070 Ti Laptop GPU used 1920 Р“вЂ” 1080, one diffuse ray
per pixel, one diffuse bounce, high geometry LOD, full specular resolution,
hybrid SSR and 0 EV. Ten warmed frames per mode, same scene camera, median GPU
time in milliseconds:

| Scene | BLAS / instances | Flat traversal | TLAS traversal | TLAS hit remap | Flat GI and reflections | TLAS GI and reflections |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cornell spheres | 8 / 8 | 4.555 | 6.329 | 0.311 | 15.305 | 17.334 |
| Intel Sponza | 401 / 401 | 40.830 | 84.358 | 0.367 | 60.318 | 106.213 |
| Village Street | 124 / 124 | 24.309 | 37.807 | 0.310 | 40.040 | 54.886 |

Final display RGB mean absolute errors were 0.009, 0.013 and 0.054 out of 255
respectively. Switching back to the flat layout produced the expected images.
Moving and restoring an actor in Cornell spheres reused all eight BLASes in
both new TLAS builds. A synthetic test with GPU-based validation confirmed
closest hits, any hits, a mirrored and scaled instance, a single-instance
TLAS, two simultaneously live TLASes, nonzero ray offsets, compaction and
sorting with zero D3D12 errors. The trial remains opt-in because traversal of
the two-level SDK layout costs more GPU time in all three measured scenes.
The next comparison should measure build time and allocation footprint on a
scene with many repeated mesh instances, and profile TLAS traversal before
choosing it for static scene rendering. Evidence is under
`engine/build/checks/radeonrays-tlas/`.

### Sponza two-level traversal diagnosis

The Sponza baseline has 401 opaque source primitives, 401 instances and 401
unique BLASes. Source glTF accessor bounds transformed by the node hierarchy
have 2,040 positive-volume overlapping AABB pairs, including 1,281 pairs where
the intersection exceeds half of the smaller box volume. The exterior brick
wall primitive alone overlaps 348 other primitive boxes. The material-based
partition includes large wall, ceiling and exterior bounds covering otherwise
independent spatial regions.

A temporary diagnostic copy of the Radeon Rays traversal kernels counted one
deterministically selected ray per 64 slots, 32,400 slots per 1080p dispatch.
Counts below are medians per active sampled ray, over 24 TLAS and 48 flat
dispatches per stage. Production shader and runtime files were preserved.

| Stage | Flat node iterations | TLAS node iterations | Top-level internal nodes | BLAS entries | Entries without a closer hit |
| --- | ---: | ---: | ---: | ---: | ---: |
| Diffuse primary | 57.64 | 118.07 | 40.61 | 10.01 | 7.69 |
| Diffuse terminal sky | 38.47 | 32.81 | 13.28 | 2.28 | 1.30 |
| Diffuse sun visibility | 38.14 | 83.47 | 31.05 | 8.36 | 7.45 |
| Specular primary | 57.85 | 116.72 | 39.72 | 9.52 | 7.19 |
| Specular terminal sky | 37.27 | 33.10 | 13.31 | 2.29 | 1.31 |
| Specular sun visibility | 40.62 | 88.93 | 32.17 | 8.17 | 7.28 |

The estimated total traversal iterations per sampled frame increased from
312.34 million to 587.80 million. About 84% of sampled diffuse primary BLAS
node accesses occurred in a shader wave branch with different instance IDs
among participating lanes. The global stack spill writes occurred fewer than
three times per thousand active sampled rays. These are software work counts,
not hardware occupancy or memory-stall counters.

The SDK traverses a Morton-built top-level hierarchy and starts local
traversal for each selected instance. It loads the inverse instance transform,
transforms the ray, recomputes its inverse direction, pushes a sentinel
and uses a nonuniform SRV index for BLAS nodes. The flat build also applies
the SDK restructuring pass, which does not run on the top-level tree.

Uninstrumented Release controls used the same 1080p Sponza camera and settings
as the original comparison, ten warmed frames per configuration. The timings
are medians of the sum of the six leaf BVH-traversal markers per frame.

| Control | Flat BVH in same run (ms) | Instanced traversal (ms) |
| --- | ---: | ---: |
| 401 original BLASes | 40.830 | 84.358 |
| One identical world-space BLAS with one identity TLAS instance | 40.619 | 44.125 |
| 109 BLASes merging adjacent primitives with equal node transform | 40.556 | 64.483 |
| 401 BLASes with leaf AABB interval recheck before instance entry | 41.417 | 84.566 |

Final display RGB MAE for each control stayed at or below 0.013/255 against
its in-run flat baseline. The single-BLAS control isolates the overhead of
the scene traversal kernel with uniform instance selection. Grouping reduces
the cost from the original two-level partition but leaves substantial
overlap. The leaf AABB recheck provides no measurable improvement. The
dominant regression is the increased traversal work from overlapping,
spatially coarse instance bounds, with nonuniform BLAS accesses adding cost.
The next candidate is a spatially partitioned static BLAS layout plus
separate BLASes for genuinely reused or moving objects. Keep the existing
flat default until static partitioning and update/memory benefits are measured.
Diagnostic scripts, captures of final textures, counts and timings are under
`engine/build/checks/tlas-traversal/`.

### Spatial BLAS/TLAS alternative

The shared ray tracing settings expose three modes through the `Ray Tracing BVH`
combo: Flat BVH, Mesh BLAS/TLAS, and Spatial BLAS/TLAS. Flat remains the default.
The legacy `ray_tracing_instanced_bvh` JSON boolean is accepted when the new
`ray_tracing_bvh_mode` setting is absent. The spatial mode takes a configurable
maximum triangle count per cluster (64K through 1024K, default 512K).

Unique opaque static triangles are assigned exactly once to a world-space
cluster using centroid partitioning with a 16-bin surface area heuristic on
the three axes. The heuristic accounts for triangle AABBs and limits split
imbalance. Repeated meshes and meshes observed changing transforms retain their
local-space BLASes. Each cluster has an identity TLAS instance and a primitive
index lookup into the existing world-space shading buffers. A shared static
cluster cache is retained across revisions when its source buffers, transforms,
triangle ranges, LOD and cluster limit match. Changes to static geometry rebuild
the static partition. The per-mesh cache and retained scene descriptors
continue to follow direct-queue fence retirement.

Release tests on RTX 3070 Ti Laptop GPU used the previous 1080p Sponza and
Village cameras and lighting settings, one diffuse ray and one bounce,
full specular resolution and high geometry LOD. Ten warmed frames per mode,
median sum of the BVH traversal leaf timings (milliseconds):

| Hierarchy | Sponza | Village Street |
| --- | ---: | ---: |
| Flat BVH | 40.78 | 23.62 |
| Mesh BLAS/TLAS | 84.35 | 37.78 |
| Spatial SAH 64K | 60.08 | 30.69 |
| Spatial SAH 128K | 55.78 | 31.22 |
| Spatial SAH 256K | 54.82 | 30.52 |
| Spatial SAH 512K | 50.12 | 28.70 |
| Spatial SAH 1024K | 49.07 | 30.81 |

The initial median centroid partition at 512K took 59.01 ms and 29.01 ms.
The SAH variant was selected for its lower traversal times and 512K as a
compromise across scenes. It produced 11 and 3 static clusters respectively.
The first rendered frame after a warmed switch to the 512K SAH mode took
1284 ms in Sponza and 310 ms in Village (including hierarchy construction,
uploads and the frame). This construction cost is higher than the median
partition; cached static clusters avoid rebuilding on subsequent transform
updates of the now-instanced meshes.

Final display RGB MAE at 512K was 0.013/255 in Sponza and 0.046/255 in Village
against each run's flat baseline. The experimental mode is still slower than
the flat hierarchy for the measured static scenes. The synthetic D3D12
GPU-based validation runner tests mixed mapped and direct primitive IDs,
mirrored instances, two live TLASes, closest hits, any hits, compaction and
sorting. Evidence, test runners and comparison results are under
`engine/build/checks/spatial-blas/`.

The final production Release rebuild and rerun at the selected 512K limit
produced these median traversal timings:

| Scene | Flat BVH (ms) | Mesh BLAS/TLAS (ms) | Spatial BLAS/TLAS (ms) | Spatial clusters |
| --- | ---: | ---: | ---: | ---: |
| Intel Sponza | 40.74 | 84.28 | 49.37 | 11 |
| Village Street | 22.76 | 36.68 | 28.12 | 3 |
| Cornell spheres | 4.29 | 5.90 | 6.64 | 1 |

The final frame comparisons stayed within 0.047/255 display RGB MAE.
Cornell node edits promoted the moving mesh into its own BLAS on the first
edit. Both the remaining static cluster and moving mesh BLAS were reused on
the subsequent edits. Adding, moving and removing another instance of that
mesh maintained correct geometry and reused both BLASes. The final synthetic
GPU-based validation run reported zero D3D12 errors. Logs are in the
`final/` subdirectory of the evidence directory.

### Spatial traversal overhead follow-up

The 512K hierarchy on Sponza was sampled with the earlier diagnostic
instrumentation. Estimated node iterations increased from 312.36 million for
the flat BVH to 339.65 million for the spatial layout (+8.7%). Approximate
component counts in millions were:

| Component | Flat | Spatial |
| --- | ---: | ---: |
| Internal BLAS nodes | 290.30 | 267.17 |
| Triangle leaves | 21.92 | 22.34 |
| Internal TLAS nodes | 0 | 34.89 |
| Instance entry leaves | 0 | 15.30 |

The original uninstrumented spatial traversal cost 49.37 ms versus 40.74 ms
for flat. About 6 ms of the difference occurred across the four sun and
terminal sky any-hit dispatches, and about 2.7 ms across the two primary
closest-hit dispatches (per-marker medians). In the spatial follow-up,
73.6% of sampled diffuse primary and 90.0% of diffuse sun BLAS accesses
occurred in wave branches with differing instance IDs. Stack spill writes
remained below four per thousand sampled active rays.

An isolated shader control removed ray transformation and restoration in the
scene traversal kernel for Sponza and Village, whose spatial instances were
all identity world-space clusters. No production shaders or runtime files
were changed. At 1080p, ten warmed frames per mode:

| Scene | Flat in control run | Spatial identity control | Original spatial |
| --- | ---: | ---: | ---: |
| Sponza | 41.29 ms | 43.77 ms | 49.37 ms |
| Village Street | 23.73 ms | 24.75 ms | 28.12 ms |

Final display RGB MAE remained at most 0.045/255 for the identity control.
The next production candidate is a world-space static cluster fast path
that retains the transform path for local-space instances. A subsequent
engine-owned traversal experiment can pack nodes into one address space and
link static TLAS children directly to the corresponding BLAS roots, removing
the per-instance descriptor selection and sentinel entry on static rays.
The tiny top-level tree can then be evaluated with SAH or wider nodes.
Evidence is under `engine/build/checks/spatial-blas/traversal-diagnosis/`
and `engine/build/checks/spatial-blas/static-fast-path/`.

### Static Fast Path integration

Spatial BLAS/TLAS now exposes `Static Fast Path` in Shared ray tracing
settings (`ray_tracing_static_fast_path`, enabled by default for the spatial
mode). The flat default and mesh-instance mode continue to use the SDK
traversal. The engine-owned `gi/radeon_scene_trace` shader consumes the
Radeon Rays 4.1 DX12 node layout and uses a retained descriptor heap for the
scene's BLAS resources. The scene records the first world-space instance
index and validates that the suffix contains identity transforms.
World-only closest-hit/any-hit variants omit transforms entirely; mixed
variants transform local-space instances and restore world rays only after
those instances. Direct and compacted ray dispatches share the existing
result remap and statistics. The SDK path remains available for A/B
comparison without rebuilding the hierarchy or resetting history.

The production Release build passed. Identical 1080p cameras and quality
settings (full diffuse/specular resolution, one diffuse ray and bounce,
REBLUR, hybrid reflections) were measured over ten warmed frames. The
quality comparison used separate processes with fresh denoiser histories:

| Scene | SDK traversal (ms) | Fast traversal (ms) | SDK direct GPU work/frame (ms) | Fast direct GPU work/frame (ms) | Final RGB MAE / 255 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Intel Sponza | 49.10 | 43.61 | 71.99 | 66.51 | 0.012 |
| Village Street | 28.04 | 24.62 | 45.75 | 42.38 | 0.045 |

Primary hit/valid counts in Sponza matched in the clean-history comparison.
The live toggle run additionally measured flat Sponza traversal at 40.67 ms
and direct GPU work at 63.19 ms. Cornell tested mixed spatial and local-space
instances and reused both BLASes across subsequent node transforms. The
synthetic GPU-based validation test covered mixed and world-only TLASes,
offset rays, mirrored/scaled instances, a local-space miss followed by a
world-space hit, closest and any hit, compaction and sorting; zero D3D12
errors were recorded. No SDK source or runtime changes were needed.

The quality-preserving target remains 60 FPS at 1080p (16.67 ms frame
budget). Direct-queue work measurements exclude application UI and
presentation, so they are a rendering cost baseline. The next work should
target total frame cost and retain fixed quality settings for comparisons.
Evidence is under `engine/build/checks/static-fast-path/`.

### Packed BLAS traversal

The spatial BVH advanced settings expose `Packed BLAS Nodes`
(`ray_tracing_packed_bvh`, disabled by default). On first use, an
engine compute shader copies the existing Radeon Rays TLAS and BLAS nodes
into a single GPU buffer and translates child indices into its address space.
TLAS children referencing world-space clusters link directly to their BLAS
roots. Leaf nodes in these clusters store their instance identity for the
existing hit remap. Local-space instances still use inverse transforms and
share packed copies of repeated BLASes. The original hierarchy remains
available for SDK and Static Fast Path traversal. The packed buffer is retained
for A/B switches until the hierarchy is retired behind its GPU fence; a new
TLAS revision requires packing again.

Release Showcase built successfully (Brixelizer disabled). D3D12 GPU-based
validation covered packed mixed and world-only TLASes, closest and any hit,
direct and compacted rays, primary ray sorting, shared local BLAS and a
single world-space root. All synthetic hit checks passed with zero D3D12
errors. Radeon Rays SDK sources and runtime were unchanged.
The Cornell Box runtime test also switched from static to mixed traversal,
moved a model node twice, added, moved and removed a repeated mesh instance,
and returned to Flat BVH. The packed scenes rebuilt successfully across all
seven geometry revisions with no runtime error reported.

The 1080p comparisons use separate processes and fresh denoiser histories,
the same cameras, LOD0, full diffuse/specular resolution, one diffuse ray
and bounce, REBLUR and hybrid reflections. Timings are medians of ten
warmed frames. Final RGB error uses the full output image.

| Scene | Static Fast Path traversal (ms) | Packed traversal (ms) | Static Fast Path direct work (ms) | Packed direct work (ms) | Final RGB MAE / 255 | Additional packed nodes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Intel Sponza | 43.43 | 42.35 | 66.32 | 65.15 | 0.013 | 456 MiB |
| Village Street | 24.42 | 20.58 | 42.14 | 38.46 | 0.045 | 114 MiB |
| Cornell Box Spheres | 5.77 | 4.12 | 18.55 | 17.03 | 0.007 | 138 KiB |

The current flat traversal control measured 40.79 / 63.34 ms in Sponza,
23.32 / 40.84 ms in Village Street, and 4.29 / 16.91 ms in Cornell Box
Spheres (traversal / direct work). Packed traversal reduced direct work
relative to Flat by 5.8% in Village Street; Flat remained faster in Sponza.
The packed-versus-flat Final RGB MAE was 0.013, 0.045 and 0.006/255,
respectively. All three packed-versus-fast comparisons had a 99th percentile
maximum RGB error of 1/255. Sponza primary hit counts matched. The additional
memory and repacking cost make this an experimental alternative; the existing
default is retained.
Evidence is under `engine/build/checks/packed-bvh/`.

### Flat BVH4 and BVH8 traversal

The Ray Tracing BVH selector exposes BVH4 and BVH8, with `bvh4` and `bvh8`
accepted by `ray_tracing_bvh_mode`. Both start with the existing Radeon Rays
world-space flat hierarchy at the selected geometry LOD. An engine compute
conversion collapses two or three binary levels per wide node. Each reachable
wide node owns a contiguous range of up to four or eight child records with
full-precision AABBs. A wave-aggregated GPU allocation pass assigns compact
ranges and a second pass resolves addresses. Leaves retain the original
binary triangle nodes and primitive IDs. The child buffer capacity is the
number of original binary edges, a conservative upper bound on wide edges.

The traversal tests the child bounds, immediately follows the nearest child
and pushes the remaining intersections. Any-hit queries stop on the first
triangle intersection. Closest hits retain barycentric coordinates and the
flat primitive ID. A stack overflow restarts traversal from the binary root
using parent links, retaining the closest intersection found so far. Geometry
revisions rebuild the wide representation, and GPU fence retirement releases
its buffers together with the original hierarchy. All shared Software GI and
Software Specular trace calls use the selected hierarchy, including compacted
and sorted rays. Conversion failures fall back to the Radeon Rays flat path.
The SDK implementation is unchanged.

The focused test is `engine/tests/render/radeonwidebvhcheck.cpp`. It covers
1, 2, 7, 257 and 513 shuffled triangles and a 65,537-triangle depth stack, closest-hit
IDs and barycentrics, any-hit visibility, inactive rays, nonzero ray offsets,
direct and compacted/sorted queries, and returning to the binary hierarchy.
The Release test passed every case with D3D12 GPU-based validation enabled
and zero D3D12 errors. The Release Showcase build also passed with Brixelizer
disabled (the same configuration as the earlier traversal comparisons).

Release measurements on the RTX 3070 Ti Laptop GPU used the same 1080p cameras,
0 EV, LOD0, full-resolution diffuse and specular tracing, one diffuse ray and
bounce, REBLUR and hybrid reflections. Each configuration ran in a separate
process with a fresh history. The table reports the median of ten warmed
frames and sums the six traversal markers once. Direct work is the sum of
direct-queue GPU execution time and excludes the application UI and Present.

| Scene | Mode | Traversal (ms) | Direct work (ms) | Final RGB MAE / 255 vs Flat | Extra node storage |
| --- | --- | ---: | ---: | ---: | ---: |
| Intel Sponza | Flat BVH | 42.59 | 65.47 | РІР‚вЂќ | РІР‚вЂќ |
| Intel Sponza | BVH4 | 32.78 | 55.38 | 0.017 | 242 MiB |
| Intel Sponza | BVH8 | 41.73 | 64.43 | 0.013 | 242 MiB |
| Village Street | Flat BVH | 23.10 | 40.62 | РІР‚вЂќ | РІР‚вЂќ |
| Village Street | BVH4 | 21.88 | 39.36 | 0.050 | 60 MiB |
| Village Street | BVH8 | 27.04 | 44.56 | 0.044 | 60 MiB |

The 99th percentile maximum RGB error is 1/255 in every wide comparison.
BVH4 reduced direct work by 15.4% in Sponza and 3.1% in Village Street. BVH8
provided little improvement in Sponza and was slower in Village Street.
The original Flat BVH default remains available and is retained as the default.

Two additional stack experiments used the same scene configurations. A 32-entry
LDS stack with transposed LDS and scratch indexing increased Sponza traversal
to 39.12 ms (BVH4) and 54.81 ms (BVH8), and Village traversal to 30.37 ms
and 34.25 ms. Transposing only the original 16-entry LDS stack measured
33.07/42.02 ms in Sponza and 22.18/27.73 ms in Village. Neither improved the
original measurements, so the original 16-entry per-ray LDS stack and
64-entry scratch addressing were retained. The repeat Flat controls measured
40.39/62.90 ms in Sponza and 23.44/41.05 ms in Village (traversal/direct work).
The result demonstrates a stable BVH4 improvement in Sponza, with a smaller
improvement in Village. The 16.67 ms frame budget still requires substantial
work. Raw final images, ray counts and timings for all configurations are
under `engine/build/checks/wide-bvh/`.

### Compressed Wide BVH4

`Compressed BVH4` (`compressed_bvh4` in settings) reuses the wide-BVH conversion
and traversal schedule. Each 64-byte node contains a shared grid origin and
scale, four child addresses, and six packed vectors of 8-bit bound coordinates.
The builder rounds the minimum coordinates down and the maximum coordinates
up, corrects possible one-cell rounding errors, and verifies that every
decoded bound encloses its source AABB with the same floating-point operations
used for traversal. If a grid cannot conservatively represent its bounds,
queries visiting that node use the original binary hierarchy. Triangle data,
primitive IDs, barycentrics, and ray generation are unchanged.

The GPU allocation pass assigns one fixed-size record to each even-depth
internal node. For a binary tree with I internal nodes and E even-depth
internal nodes, E - 1 <= 2 * (I - E), so floor((2I + 1) / 3) records are
sufficient without a CPU readback. The full-precision and compressed modes
share the existing scene lifetime and fence-retirement mechanism. The original
Radeon Rays binary BVH remains available for triangle access and fallback.

DXC confirmed the 64-byte compressed node size. Release Showcase built
successfully with Brixelizer disabled, and the extended GPU test passed all
previous cases plus geometry translated 1,048,576 units from the origin.
Closest-hit primitive IDs and barycentrics and any-hit visibility matched the
original binary traversal with zero D3D12 validation errors.

The same fixed 1080p cameras, 0 EV, LOD0, full-resolution diffuse and specular
tracing, one diffuse ray and bounce, REBLUR and hybrid reflections were used on
the RTX 3070 Ti Laptop GPU. Direct-queue work and traversal are the median of
ten warmed frames. The final compressed shader was rechecked after adding
finite decoded-bound validation. Results use the ordinary BVH4 baseline from
the same test batch and the repeated final compressed run.

| Scene | Mode | Traversal (ms) | Direct work (ms) | Extra node/address bytes | Final RGB MAE / 255 |
| --- | --- | ---: | ---: | ---: | ---: |
| Intel Sponza | BVH4 | 32.91 | 55.51 | 254,241,460 | РІР‚вЂќ |
| Intel Sponza | Compressed BVH4 | 30.13 | 52.67 | 174,479,412 | 0.016 |
| Village Street | BVH4 | 21.97 | 39.47 | 63,884,708 | РІР‚вЂќ |
| Village Street | Compressed BVH4 | 22.45 | 39.82 | 43,842,468 | 0.045 |

The 99th percentile maximum RGB difference was 1/255 in both scenes. The
additional reserved node and address storage decreased by approximately 31%.
Total VRAM includes the original binary hierarchy and other render resources.
Sponza traversal improved by 8.4%, while Village traversal was slightly slower.
The default Flat BVH mode was retained. Evidence is in
`engine/build/checks/compressed-bvh4/` and its `final/` subdirectory.

PIX 2612.15 captured one warmed frame per scene and mode. The following
hardware counters use the six individual traversal dispatches to avoid
double-counting nested markers. Percentages and active lanes are dispatch
medians, bytes are summed. Warp activity is
`sm__warps_active.avg.pct_of_peak_sustained_elapsed`, and Long Scoreboard is
`smsp__warp_issue_stalled_long_scoreboard_pipe_l1tex_per_warp_active.pct`.

| Scene | Mode | Active warps (%) | Long Scoreboard (%) | LG Throttle (%) | Active lanes | DRAM (GB) | L2 (GB) |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Intel Sponza | BVH4 | 56.5 | 51 | 1 | 4 | 2.732 | 9.926 |
| Intel Sponza | Compressed BVH4 | 57.5 | 21 | 0.5 | 5 | 1.840 | 5.702 |
| Village Street | BVH4 | 49 | 39 | 1 | 3 | 1.243 | 5.026 |
| Village Street | Compressed BVH4 | 50.5 | 16.5 | 0 | 3.5 | 0.950 | 3.148 |

Compression reduced Sponza DRAM traffic by 32.7% and L2 traffic by 42.6%.
Village traffic fell by 23.6% and 37.4%. The Long Scoreboard fraction also
decreased substantially in both scenes. This counter measures the fraction of
warp issue stalls associated with dependent memory operations. The live Village traversal time
increased slightly despite reduced traffic, so the added decode cost and
other stalls require profiling. The PIX replay counters are kept separate
from the live timing measurements. Four captures, individual counter CSVs and
the traversal summary are under `engine/build/checks/compressed-bvh4/pix/`.

### Vectorized node loads and deferred-node pruning

The compressed node is now represented by four `uint4` blocks with offsets
0, 16, 32 and 48. The original 64-byte storage layout is preserved, including
all six packed coordinate words and four child addresses. DXC emitted four
full-mask 16-byte DXIL loads for the compressed node, compared with the five
loads emitted for the previous field layout. The build and traversal still
use the same conservative AABB decoding operations.

`Prune Deferred Nodes` (`ray_tracing_prune_pending` in settings) enables an
additional closest-hit permutation for Compressed BVH4. Pending entries carry
both their address and the original box entry distance. When popped, an entry
beyond the closest triangle intersection is skipped, with an origin-dependent
floating-point margin to keep the test conservative. Any-hit traversal and
the other BVH modes keep their existing address-only stacks. The retained
pruned variant uses eight `uint2` entries per lane in a transposed 4 KiB LDS
stack and 32 paired spill entries in the existing 64-word per-ray scratch
allocation. If more than 40 pending entries are needed, the binary fallback
retains the closest hit so far. No additional GPU buffer is allocated.

The Release Showcase build passed with Brixelizer disabled. The extended
GPU-based validation test passed with pruning on and off, including 65,537
overlapping triangles, far-origin geometry, compacted/sorted queries and
nonzero ray offsets. No D3D12 errors were reported.

All configurations use the same 1080p scenes, LOD0, full-resolution diffuse
and specular rays, one diffuse ray and bounce, REBLUR and hybrid reflections.
The medians use ten warmed live frames. Direct work excludes UI and Present.

| Scene | Variant | Traversal (ms) | Direct work (ms) | Diffuse closest (ms) | Specular closest (ms) |
| --- | --- | ---: | ---: | ---: | ---: |
| Sponza | Original five loads | 29.72 | 52.17 | 8.29 | 7.66 |
| Sponza | Four vector loads | 30.07 | 52.58 | 8.44 | 7.72 |
| Sponza | Prune, 16 paired LDS entries | 31.69 | 54.12 | 9.29 | 8.62 |
| Sponza | Prune, 8 paired LDS entries | 30.16 | 52.67 | 8.41 | 7.74 |
| Village | Original five loads | 22.26 | 39.55 | 6.45 | 6.09 |
| Village | Four vector loads | 22.48 | 39.85 | 6.53 | 6.21 |
| Village | Prune, 16 paired LDS entries | 23.99 | 41.25 | 7.37 | 6.95 |
| Village | Prune, 8 paired LDS entries | 23.90 | 41.64 | 7.01 | 6.57 |

The vector-only repeat using a different four-block arrangement measured
30.02/52.50 ms in Sponza and 22.43/39.79 ms in Village. The two vector
measurements did not demonstrate a live GPU speedup. Reducing the paired LDS
stack recovered the original closest-hit time in Sponza, but Village remained
slower. Pruning is available for further A/B tests and defaults to disabled.
The four-load format remains byte-compatible with the previous layout.

All compared final images had a 99th percentile maximum RGB error of 1/255,
and mean absolute RGB error no greater than 0.048/255 versus the original
compressed traversal. Primary hit counts matched in both scenes. These
experiments measured live GPU timing and DXIL load instructions. A new
hardware counter replay is still needed to attribute the time differences.
Evidence is under `engine/build/checks/wide-traversal-opt/`.

### Multi-triangle leaves

The Compressed BVH4 mode exposes `Triangles per leaf (max)` with values
1, 2, 4 and 8 (`ray_tracing_leaf_triangles` in settings). The original
single-triangle traversal remains the default. Changing this setting rebuilds
the hierarchy and invalidates the GI and reflection histories.

Clustered builds find maximal binary subtrees within the selected leaf budget
with a bounded expansion. The wide builder keeps the conservative bound of
each selected subtree and replaces the individual leaf visits with an address
and triangle count. Packed singleton leaves share the same traversal path.
Each triangle retains its original primitive ID and all three exact vertices
in a 40-byte record. Records belonging to a leaf are contiguous. The builder
reserves one packed record per source triangle and allocates disjoint ranges
using wave-aggregated counters. The original binary hierarchy is retained for
stack overflow and unrepresentable compressed grids. Within a leaf, closest
hits update the distance and barycentrics for every candidate, and any-hit
queries terminate as soon as a triangle is intersected. Ordered barycentric
and distance tests reject invalid intersections for parallel rays.

The extended GPU-based validation test passed for leaf budgets 1, 2, 4 and 8,
both closest-hit and any-hit queries, direct and compacted dispatches,
primary sorting, pruning on and off, nonzero offsets, far-origin geometry,
65,537 overlapping triangles, and an explicit parallel-ray and empty-space
fixture. No D3D12 errors were reported. The Release Showcase build passed
with Brixelizer disabled.

The live comparison used the same saved cameras, 1080p, LOD0, full-resolution
diffuse and specular tracing, one diffuse ray and bounce, REBLUR, hybrid
reflections and ten warmed measured frames per configuration. Direct work
excludes UI and Present. Times are medians.

| Scene | Max triangles per leaf | Traversal (ms) | Direct work (ms) | Final RGB MAE / 255 |
| --- | ---: | ---: | ---: | ---: |
| Sponza | 1 | 30.91 | 53.70 | РІР‚вЂќ |
| Sponza | 2 | 30.01 | 52.77 | 0.013 |
| Sponza | 4 | 31.09 | 53.87 | 0.013 |
| Sponza | 8 | 33.90 | 56.64 | 0.014 |
| Village | 1 | 23.74 | 41.47 | РІР‚вЂќ |
| Village | 2 | 21.94 | 39.49 | 0.046 |
| Village | 4 | 21.69 | 39.29 | 0.045 |
| Village | 8 | 23.19 | 40.87 | 0.045 |

The 99th percentile maximum RGB difference is 1/255 in all clustered
comparisons. Primary hit counts match the single-leaf control, while secondary
ray counts differed slightly. The packed triangle buffer adds 149,553,840
bytes in Sponza and 37,579,280 bytes in Village. Larger leaf budgets can require
more triangle tests after the cluster bound is intersected, so fewer node
visits alone cannot establish a speedup.

Repeating the single-leaf and two-triangle comparison in reverse order
produced 30.80 / 29.96 ms traversal and 53.55 / 52.71 ms direct work in
Sponza, and 23.14 / 21.92 ms traversal and 40.76 / 39.44 ms direct work in
Village. This confirmed a small improvement in both scenes. The two-triangle
mode remains optional given its additional memory reservation and the need
for validation in additional scenes. Evidence is under
`engine/build/checks/multi-triangle-leaves/`.

PIX captured the same Sponza preset after ten warm-up frames for both modes.
Six individual traversal dispatches were counted once. The replay EOP
durations and hardware counters are recorded separately from live GPU times.

| Counter | Single leaf | Two-triangle maximum |
| --- | ---: | ---: |
| Traversal EOP (ms) | 50.08 | 49.24 |
| EOP-weighted warp occupancy (%) | 58.46 | 58.55 |
| Median active lanes per instruction | 5 | 5 |
| Median registers per CS thread | 48 | 48 |
| Median Long Scoreboard (%) | 21 | 20 |
| Sector-weighted L1 hit rate (%) | 90.65 | 91.07 |
| L1 requested bytes (GB) | 62.76 | 60.31 |
| Global load miss bytes (GB) | 5.50 | 4.93 |
| L2 traffic (GB) | 5.70 | 5.14 |
| DRAM read and write (GB) | 1.84 | 1.57 |

The two-triangle version reduced logical L1 traffic by 3.9%, global load
miss bytes by 10.2%, L2 traffic by 9.7% and DRAM traffic by 14.5%. Warp
occupancy, active lanes and median register count were nearly unchanged.
The measured improvement is consistent with reduced memory traffic.
Per-ray visited-node and triangle-test counts would be needed to attribute
the change to specific parts of traversal. Counter CSVs are saved under
`engine/build/checks/multi-triangle-leaves/pix/`. The temporary PIX captures
were removed after successful export.

### Traversal register pressure and group occupancy

The two-triangle Compressed BVH4 configuration was used as the control at
1080p, LOD0, and the same camera presets, ray budgets and denoisers as in
the previous comparison. A new PIX capture used the six traversal dispatches
and included register allocation, shared memory, CTA and warp launch stalls.

The 64-thread kernels used a 16-entry LDS stack (4 KiB per group). Closest-hit
kernels used 56 registers per thread and any-hit kernels used 47РІР‚вЂњ48. Achieved
occupancy was 58.55% when weighted by replay EOP duration. Register allocation
stalled launches for 0РІР‚вЂњ1% of cycles, while CTA and shared-memory allocation
stalls both measured 22РІР‚вЂњ23%. On the tested Ampere GPU, either a 16-CTA
limit or a 64 KiB shared-memory allocation can restrict the 64-thread
configuration to 32 resident warps per SM.

Changing the unrolled child loop to a loop reduced the static DXIL
instruction count substantially, while the actual closest-hit register
count fell by only one register. Processing the decoded AABB slabs in
sequence with early rejection reduced closest-hit registers to 48 with no
reported local-memory loads or stores. Occupancy remained approximately
58.5% with the original group and LDS allocation. The additional control
flow increased replay traversal time. The 128-thread variants therefore
tested the group size and LDS capacity independently of those changes.

The best live timing used 128 threads, 12 local stack entries (6 KiB per
group), the original unrolled wide-child bounds test, and deferred binary
fallback field loads. Compressed BVH4 now uses the 128-thread dispatch and
the 12-entry address-only local stack. The other wide traversal dispatch
sizes are unchanged. The global pending-stack capacity and the binary
fallback retain their existing correctness guarantees.

| Variant | Closest-hit registers | EOP-weighted occupancy (%) | Six-dispatch replay EOP (ms) |
| --- | ---: | ---: | ---: |
| 64 threads, 16 stack entries | 56 / 56 | 58.55 | 49.22 |
| 64 threads, loop child traversal | 55 / 55 | 58.64 | 52.68 |
| 64 threads, sequential slabs | 48 / 48 | 58.48 | 55.31 |
| 128 threads, 12 entries, deferred fallback loads | 56 / 55 | 64.72 | 47.61 |
| 128 threads, 12 entries, sequential slabs | 47 / 47 | 67.59 | 52.36 |

Both 128-thread variants eliminated the CTA launch stalls. Closest-hit
register allocation stalls reached 25% in the faster version and 17РІР‚вЂњ18%
with sequential slabs. Closest-hit occupancy rose from 61/60% to 66/65%
and 72/71% respectively. The higher occupancy of the sequential-slab
variant did not compensate for its extra execution cost. Neither reported
local-memory loads or stores. The sequential-slab experiment is not
enabled in the production shader.

Initial live traversal medians were 33.40 / 23.56 ms in Sponza / Village
for the 64-thread control, 29.08 / 21.34 ms for the fastest 128-thread
variant, and 30.69 / 22.98 ms for the 128-thread sequential-slab variant.
All static image comparisons maintained a 99th percentile maximum RGB
difference of 1/255.

The reverse-order repeat used the production Release library for the
retained implementation. Traversal was 30.20 / 29.21 ms in Sponza and
21.98 / 21.50 ms in Village for the control and retained version. Direct
GPU work was 52.89 / 51.90 ms and 39.46 / 39.04 ms respectively. The
repeat confirms a 3.3% and 2.2% traversal improvement under the tested
conditions. The larger first-sweep deltas were sensitive to run order.
The focused GPU-based validation test passed all leaf budgets and pruning
variants with zero D3D12 errors. The Release Showcase build passed with
Brixelizer disabled. Raw measurements remain under
`engine/build/checks/register-pressure/`, and temporary PIX captures were
removed after successful export.

### Local ray compaction and warp divergence

The Compressed BVH4 traversal was tested with group-local active-ray
compaction and direction bins at 1080p on the same Sponza and Village camera
presets. The existing 128-thread group and 12-entry local stack were retained.
Each active ray carries its original index, and inactive rays write a miss to
that same output index. The permutation and count temporarily use the LDS
stack before traversal starts. This needs no additional dispatch or buffer.

The selected implementation compacts any-hit rays. A wave reserves one
contiguous range using a wave count and one shared atomic, and each active lane
writes its ray index using its wave prefix count. Group barriers protect
initialization, publication and consumption of the permutation before the
shared memory is reused for traversal. Closest-hit kernels stay unchanged.

| Variant | Sponza traversal / direct work (ms) | Village traversal / direct work (ms) |
| --- | ---: | ---: |
| Control | 29.034 / 51.625 | 21.210 / 38.755 |
| Local active compaction, both query types | 28.203 / 50.990 | 20.339 / 37.814 |
| Eight direction octants, both query types | 27.308 / 49.867 | 20.370 / 37.886 |
| 16 direction bins, both query types | 27.259 / 49.869 | Not measured |
| Octants for closest hit, active compaction for any hit | 27.284 / 49.847 | 20.299 / 37.765 |
| Wave-prefix active compaction, any hit | 27.430 / 50.066 | 20.348 / 37.819 |
| Wave-prefix active compaction, both query types | 27.222 / 49.783 | 20.472 / 37.962 |

Direction-sorted variants gave a small additional Sponza improvement, and a
wave-prefix/octant combination regressed in Village. The simpler any-hit
compaction gives a consistent improvement in both scenes and has three group
barriers. The compiled optimized shader is identical to the measured version.

Fresh Sponza PIX captures measured the following instruction-weighted lane
counts (predicated-on thread instructions divided by executed warp
instructions) and dispatch EOP durations. These counters include the local
compaction work in its existing dispatch.

| Traversal | Active lanes before | Active lanes after | EOP before (ms) | EOP after (ms) |
| --- | ---: | ---: | ---: | ---: |
| Diffuse closest hit | 10.36 | 10.36 | 12.939 | 12.938 |
| Diffuse terminal sky | 4.10 | 7.61 | 6.367 | 5.556 |
| Diffuse sun | 6.09 | 9.11 | 6.091 | 5.487 |
| Specular closest hit | 8.83 | 8.83 | 11.990 | 11.979 |
| Specular terminal sky | 3.71 | 7.29 | 5.917 | 5.040 |
| Specular sun | 2.76 | 6.54 | 4.283 | 3.460 |

Combined any-hit lanes increased from 4.29 to 7.87 per warp instruction
(83.5%), and the six-dispatch average increased from 7.04 to 9.02 (28.0%).
Any-hit warp instruction count fell from 2.917 billion to 1.614 billion.
The six-dispatch replay time fell from 47.59 to 44.46 ms. EOP-weighted resident
warp occupancy fell from 64.85% to 50.34% because compacted work leaves more
warps without active rays. It still executed faster with essentially the same
register count. The four any-hit dispatches fell from 22.66 to 19.54 ms.
The counter exports are in `engine/build/checks/ray-divergence/pix-baseline/`
and `engine/build/checks/ray-divergence/pix-fast-any/`.

The reverse-order Release repeat used ten warmup and ten measured frames,
with the final shader running first. Sponza traversal fell from 30.35 to
27.62 ms (9.0%) and direct GPU work fell from 53.42 to 50.26 ms (5.9%).
Village traversal fell from 21.73 to 21.56 ms (0.8%), while direct GPU work
changed from 39.39 to 39.48 ms (+0.2%). The Village benefit is therefore
small and sensitive to run-to-run variation. Both static image comparisons
had a 99th percentile maximum RGB difference of 1/255; the mean absolute
RGB differences were 0.014/255 and 0.043/255 respectively. The focused GPU
check covered entirely inactive and partially populated groups, all leaf
budgets, direct and compacted queries, and returned zero D3D12 errors with
GPU-based validation. Hardware captures were removed after export. Live
repeat results are under `engine/build/checks/ray-divergence/repeat/`.

### Closest-hit traversal divergence

The control was the retained Compressed BVH4 configuration with local any-hit
compaction, two triangles per leaf, 128 threads, 1080p, and the same camera and
ray settings as the preceding measurements. Splitting internal-node and leaf
processing into separate phases, with and without speculative leaf postponement,
increased Sponza traversal time by 23РІР‚вЂњ27%. Predicating triangle intersection
and child selection, using a child-hit mask, sorting pending children, unrolling
two-triangle leaf tests and transposing the LDS stack gave small, inconsistent
improvements. The final experiment assigned several rays to each wave and
refilled idle lanes during traversal.

| Variant | Sponza diffuse closest (ms) | Sponza specular closest (ms) | All six traversals (ms) |
| --- | ---: | ---: | ---: |
| Control | 8.155 | 7.511 | 28.313 |
| Separate node/leaf phases | 11.774 | 11.091 | 34.960 |
| Speculative leaf postponement | 11.913 | 11.075 | 35.636 |
| Predicated triangle results | 8.042 | 7.444 | 27.717 |
| Child hit mask | 8.095 | 7.390 | 28.209 |
| Sorted pending children | 8.162 | 7.463 | 27.917 |
| Two rays per lane, refill every 8 steps | 8.667 | 7.587 | 29.131 |
| Four rays per lane, refill every 8 steps | 8.288 | 7.067 | 28.028 |
| Four rays per lane, refill every 16 steps | 8.007 | 6.989 | 27.212 |
| Unroll two-triangle leaves | 7.931 | 7.312 | 27.452 |

The four-ray/16-step prototype improved traversal in Village from 20.371 to
19.605 ms and direct GPU work from 37.872 to 37.386 ms. PIX replay on Sponza
showed 10.36 to 11.80 active lanes per diffuse closest-hit instruction and
8.83 to 10.75 for specular closest hit. Replay durations changed from 12.94 to
12.92 ms and 11.98 to 11.32 ms respectively. Register counts increased from
56/55 to 64/64, and achieved occupancy fell from 66/65% to 60/59%.

The production implementation gives each 128-thread compressed closest-hit
group up to 512 rays. Waves reserve contiguous ranges within the group using
one shared atomic. Barriers protect the reservation counter before LDS is
reused for stacks. Every 16 traversal steps, finished lanes publish their hits
and acquire pending rays in their wave's range using a wave-prefix count.
Original ray indices address the hit and global overflow-stack buffers. The
bounded and continuous traversal schedules share the BVH loop. The normal
any-hit and optional deferred-node pruning schedules keep their original
dispatch coverage and produce byte-identical optimized DXIL to the control.
The C++ pipeline defines the rays-per-lane constant and uses it to calculate
dispatch coverage. No extra buffer, dispatch or vendor source changes are needed.
DXC compiled all 32 traversal permutations. The Release engine library built,
and the focused GPU validation test passed direct, compacted and sorted
queries, all leaf budgets and pruning variants with zero D3D12 errors. Its
fixtures include an entirely inactive 512-ray range and a partial final group.
The Showcase initially linked to a temporary executable while its regular
Release executable was in use. After closing the running instance and measuring,
the normal Release executable linked successfully with Brixelizer disabled for
the controlled configuration. The temporary executable and its PDB were removed.

With the rebuilt Release library, the reverse-order repeat ran the production
variant first and used ten warmup and ten measured frames per scene and variant.
Sponza diffuse/specular closest-hit medians changed from 7.892/7.221 to
8.144/7.089 ms, total traversal from 27.281 to 27.670 ms, and direct GPU work
from 49.843 to 50.443 ms. Village diffuse/specular medians changed from
6.201/5.974 to 5.729/5.552 ms, total traversal from 21.070 to 20.865 ms, and
direct GPU work from 38.777 to 39.744 ms. The production repeat therefore
shows improved closest-hit time in Village and an effectively neutral closest-hit
time in Sponza. The full-frame improvement is not established. Static final
image comparisons maintained a 99th percentile maximum RGB difference of
1/255 and mean absolute RGB differences of 0.014/255 and 0.043/255.
The production Sponza capture confirms the reduced dispatch size and lane
utilization improvement against the preceding control capture (same shader,
camera and settings).

| Closest-hit dispatch | Control active lanes | Production active lanes | Control EOP (ms) | Production EOP (ms) |
| --- | ---: | ---: | ---: | ---: |
| Diffuse | 10.36 | 11.77 | 12.938 | 13.029 |
| Specular | 8.83 | 10.73 | 11.979 | 11.476 |
| Combined (instruction-weighted lanes) | 9.61 | 11.28 | 24.917 | 24.505 |

The two closest-hit dispatches launch 518,400 threads each, down from
2,073,600, and execute 2.811 billion warp instructions, down from 3.135
billion. Predicated-on thread instructions rise from 30.119 to 31.700 billion.
The register counts rise from 56/55 to 63/64 per thread due to scheduling and
persistent ray state. Achieved occupancy changes from 66/65% to 60/59%.
The lane count increases by 17.4% across closest-hit dispatches, while their
combined replay time decreases by 1.7%. These observations support keeping
the refill experiment in the Compressed BVH4 mode, with the cost of additional
state and no confirmed whole-frame speedup. All generated PIX captures were
removed after successful counter export.
The sweep, repeat and raw PIX exports are under
`engine/build/checks/closest-divergence/`.

### Register pressure during closest-hit wave refill

The wave-refill configuration above served as the control. Reloading ray
directions and precomputed offsets, reloading full ray data per batch, packing
the assignment state, sequential scalar slabs, and reconstructing barycentrics
after traversal were compared with retaining the closest hit in LDS. The
selected variant keeps the two barycentric coordinates and primitive ID in a
three-word per-lane LDS record. New rays initialize that record to a miss;
closer triangle intersections replace it, and the record is read when a ray
completes or falls back to the binary hierarchy. Reducing the local pending
stack from twelve to nine words keeps the total LDS allocation at 6 KiB per
group. The existing global overflow stack retains the full capacity.

| Sponza closest-hit PIX metric | Control diffuse / specular | LDS diffuse / specular |
| --- | ---: | ---: |
| Registers per thread | 63 / 64 | 55 / 55 |
| Achieved occupancy (%) | 60 / 59 | 67 / 66 |
| Active lanes per warp instruction | 11.77 / 10.73 | 11.60 / 10.54 |
| Replay EOP (ms) | 13.029 / 11.476 | 12.647 / 11.000 |

The reverse-order Release A/B confirms the selected variant in both scenes.
Sponza diffuse/specular closest hit changed from 7.970/6.958 to 7.811/6.774
ms and Village from 5.196/5.040 to 4.997/4.887 ms. Total traversal changed
from 27.117 to 26.954 ms and 18.871 to 18.583 ms respectively. The static
image comparisons have a 99th percentile maximum RGB difference of 1/255.
The focused GPU validation passed with zero D3D12 errors. The optimized
production shader is byte-identical to the profiled LDS variant. Normal
any-hit and deferred-node pruning permutations retain identical optimized
DXIL. PIX replay of the slower barycentric reconstruction experiment failed
under low system memory/disk space; the generated temporary capture was
removed, and the successful hardware counter exports were preserved.
Results are under `engine/build/checks/refill-registers/`.

### Ray-hit material mip selection

Software GI and Software Specular hit lighting sampled base-color and metallic
textures at mip zero. Material textures already have uploaded mip chains and
trilinear samplers, so hit lighting now chooses a fractional mip explicitly.
The ray's traveled distance, incidence angle, and approximate cone width give
a world-space footprint. The primary specular cone is derived from trace
resolution and receiver roughness. Diffuse paths use a conservative fixed cone
spread. Triangle world-space edges and barycentric gradients convert each UV
set to its own texels-per-world-unit estimate using the actual texture
dimensions. LOD is clamped to the mip range exposed by the texture SRV.

The shared hit-lighting cache now stores incoming lighting before material
reflectance. A specular cache hit evaluates the material with its own ray
footprint, preventing a diffuse ray's mip selection from being applied to a
different reflection footprint. The cache entry layout and visibility reuse
are preserved. This is an approximate single-segment ray cone; the footprint
does not accumulate across path bounces.

DXC compiled all twelve Software GI update permutations and the cache lookup.
The 1080p Release A/B with the retained LDS traversal shader completed in
Sponza and Village. Sponza median diffuse/specular hit shading changed from
1.622/0.644 to 1.560/0.689 ms; Village from 0.771/0.676 to 0.741/0.817 ms.
Direct GPU work changed from 49.244 to 49.065 ms and 36.436 to 36.258 ms,
respectively. The final image P99 maximum RGB difference is 1/255 in Sponza
and 2/255 in Village; mean absolute differences are 0.153/255 and 0.121/255.
No motion or texture-cache hardware-counter measurement was made for this
change. The static images and timings are under
`engine/build/checks/ray-material-mips/`.

### Current software tracing hardware profile

The controlled Release configuration used Compressed BVH4, two triangles per
leaf, geometry LOD0, 1920 Р“вЂ” 1080, one diffuse ray per pixel, one bounce,
hybrid reflections, sky and hit-lighting caches, and the LDS closest-hit
refill variant. CSM visibility reuse, global ray compaction and ray pairing
were disabled to match the preceding comparisons. On the RTX 3070 Ti Laptop
GPU, ten steady frames gave the following median direct GPU work.

| Scene | Direct GPU work (ms) | GI + reflections (ms) | BVH traversal (ms) | Closest hit (ms) | Sun shadows (ms) | NRD (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Intel Sponza | 48.647 | 44.148 | 26.252 | 14.209 | 6.507 | 6.790 |
| Village Street | 35.916 | 31.639 | 18.323 | 9.732 | 4.846 | 5.959 |

The Sponza PIX capture exported 41 supported NVIDIA counters. Replay timing
and hardware counter collection were separate. The following duration-weighted
metrics describe replay dispatches; active lanes are weighted by executed
warp instructions.

| Dispatch group | EOP (ms) | Occupancy (%) | Active lanes | Long Scoreboard (%) | L1 throughput (%) | L1 hit (%) | DRAM throughput (%) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Closest hit | 23.528 | 66.53 | 11.10 | 28.07 | 87.60 | 91.00 | 9.00 |
| Any hit | 19.519 | 30.98 | 7.86 | 31.98 | 50.15 | 89.25 | 7.82 |
| Hit lighting | 3.212 | 52.55 | 15.73 | 82.09 | 43.85 | 71.83 | 59.16 |
| Sky cache claim, generate and resolve | 5.806 | 59.42 | 23.15 | 75.72 | 33.33 | 66.67 | 44.21 |
| Shared hit lighting cache query | 1.371 | 56.00 | 23.98 | 89.00 | 33.00 | 49.00 | 61.00 |
| NRD | 10.10 | 54.05 | 30.44 | 30.07 | 57.62 | 73.59 | 32.38 |

The six traversal dispatches recorded 58.77 GB of L1 sector traffic, of which
58.25 GB was global buffer load traffic, zero material texture sectors, 5.61 GB
of L2 traffic and 1.73 GB of DRAM reads plus writes. These are replay traffic
counts, not allocated memory. Both closest-hit shaders used 56 registers,
with approximately 21% register allocation launch stalls and 18РІР‚вЂњ19% shared
memory allocation launch stalls. Local memory load/store sectors were zero.
The any-hit dispatches used 48 registers, with 21РІР‚вЂњ41% achieved occupancy.
The live ray counters recorded 2.488 million valid sky/sun rays within 8.294
million submitted slots, making direct production of compact visibility work
a candidate for a targeted A/B test.

An additional Sponza control forced all three material texture samples to
mip zero while retaining the current incoming-light cache representation.
The original shader was restored and its hash verified after capture.

| Three hit shading dispatches | Mip zero | Dynamic mip selection |
| --- | ---: | ---: |
| EOP (ms) | 3.283 | 3.212 |
| Texture sector traffic (MB) | 33.848 | 51.767 |
| Texture miss sector traffic (MB) | 28.130 | 33.943 |
| Weighted texture hit rate (%) | 16.90 | 34.43 |
| DRAM reads (MB) | 678.12 | 690.33 |
| DRAM writes (MB) | 179.42 | 179.40 |

The dynamic mip selection improved texture hit rate but increased logical
texture sector requests and miss traffic. The shading replay time changed
slightly. Material texture traffic is small relative to hit shading's 4.12 GB
of L1 sector traffic, so further texture filtering changes offer limited
opportunity for the measured bottleneck. Diffuse hit lighting used 72
registers and 52% occupancy, compared with 64 registers and 58% in the mip-zero
control. The specular hit lighting shader retained 64 registers and 53%
occupancy in both captures.

Prospective experiments, in order of the measured opportunity:

- Repeat the existing conservative CSM hit visibility option with the current
  traversal and camera motion. The two sun BVH traversals total 8.93 ms in
  replay; the existing conservative CSM experiment previously reduced sun
  shadow live work from 11.03 to 3.43 ms in an older Sponza configuration.
- Emit dense visibility work directly from the shadow and sky ray producers,
  preserving the original destination indices. Test the sky cache representative
  work and accumulation separately from full-size ray generation and resolution.
- Profile sampled node visits, triangle tests, pending-stack depth and binary
  fallbacks. Test a spatially tiled ray dispatch mapping without a global
  sorting dispatch and a locality-preserving wide-node/triangle layout at build.
- Evaluate a shared compact hit-surface record for cache lookup, visibility ray
  generation and shading. Precompute the per-triangle texel density used for
  mip selection to reduce repeated geometry loads and per-hit calculations.
- Measure whether the sky and bounced diffuse signals can share denoising work
  with current history and hit-distance semantics, without changing vendor code.

Raw current and control counters, root timings, live timing traces, summaries
and source restoration evidence are under `engine/build/checks/current-ray-profile/`.
Both generated PIX captures were removed after export. No production rendering
code or settings were changed by this profiling task.

### Cornell Box software GI prototype

Software GI is opt-in through the Showcase SSGI settings. It uses a Radeon Rays world-space BLAS and 216 probes with 96 rays per
probe by default. Closest-hit queries gather surfaces. Any-hit queries check visibility to the first active point light. A compute pass
stores directional irradiance and distance moments, and a fullscreen pass resolves the probes at the G-buffer surfaces.
Camera motion leaves the probe cache intact. Changes to opaque geometry rebuild the BLAS and primary hits. Changes to the
selected light update the shadow rays and probe lighting.

Release A/B captures used a 1920 Р“вЂ” 1080 target, 0 EV, 100% shadow strength, a 0.65 m side step, and a 27Р’В° turn with SSR disabled.
The red wall left the frame. A patch on the rear wall retained a red-minus-green linear HDR difference of 0.0724 in Software GI.
Hybrid changed from 0.0582 to 0.0362 at the same patch. The luminance of a floor patch near the matte sphere changed by about
0.04% with Software GI and 28% with Hybrid on this path. The coarse irradiance field still shows local variations on the walls.
The captures and measurement scripts are under `engine/build/checks/software-gi-cornell/`.

The separate timing runs recorded a 1.61 ms median and 2.02 ms P95 for the cached Software GI resolve on the RTX 3070 Ti Laptop
GPU. Point RSM, SSGI trace, SSGI filter and Hybrid composite totaled 35.44 ms at the median and 39.47 ms at P95 on the same
camera move. These samples cover the steady camera path. The Software GI numbers exclude BVH construction and probe updates
after changes to geometry or lighting.

Showcase Release built successfully. DXC compiled the resolve and both compute variants. The isolated Software GI run with
D3D12 GPU-based validation, GPU mesh culling disabled, and raster point shadows disabled reported zero errors and warnings.
Software GI's own shadow rays were active during that validation run.

#### Probe diagnostics and ray budget

The Showcase Debug view shows probe irradiance as circles and rejected probes as red crosses. The 96, 192, and 384 ray budgets
allocate their own trace buffers and share the existing scene BLAS. The Release capture switched through all three budgets and
returned to 96 rays. It built the BLAS once and reproduced the original 96-ray HDR image and marker overlay byte for byte.

The comparison uses a fixed camera and ceiling light at 1920 Р“вЂ” 1080 and 0 EV. Local luminance variation measures the RMS of
the linear back-wall crop after subtracting a 77 Р“вЂ” 77 local box average and discarding the crop border. Rejected probe markers
were identical across budgets. The fixed-grid lighting became smoother as the ray budget increased.

| Rays per probe | Back-wall luminance residual RMS | Light update median (GPU) | Light update P95 (GPU) |
| ---: | ---: | ---: | ---: |
| 96 | 0.02805 | 1.42 ms | 1.52 ms |
| 192 | 0.01739 | 2.62 ms | 2.74 ms |
| 384 | 0.01174 | 5.27 ms | 5.34 ms |

Light update timings sum shadow-ray generation, any-hit traversal, and probe lighting while shifting the ceiling light by
3 cm per frame. The steady 1080p resolve took about 2.06 ms at each budget. Probe lighting was the largest update cost at
384 rays (4.46 ms median). BVH construction and closest hits are measured separately when the budget changes.
Captures, the comparison sheet, and timing logs are under `engine/build/checks/software-gi-probe-budget/`.

#### Half-resolution pixel rays

The optional pixel mode shares the probe mode's scene BLAS and point-light hit shader. It traces one cosine-weighted diffuse ray
per half-resolution G-buffer sample, then traces a finite visibility ray from each eligible hit to the light. Reprojection uses
the previous view-projection matrix, depth, and normal. The history blends with an effective sample count capped at 64.
A depth- and normal-weighted 3 Р“вЂ” 3 filter also upsamples the result. Geometry changes, light changes, and mode switches invalidate
history. The trace size is capped at 960 Р“вЂ” 540.

The comparison keeps the 1920 Р“вЂ” 1080 Cornell Box camera, one ceiling light, 100% shadow strength and 0 EV fixed, with SSR disabled.
The pixel result develops a localized red and green contact shadow under the matte sphere. It resolves the wall junctions with
fewer broad probe-grid lighting variations. Fine noise remains visible in the accumulated result. Captures and timing data are
under `engine/build/checks/software-gi-pixel-ab/`.

In a separate Release timing run on the RTX 3070 Ti Laptop GPU, pixel GI took 1.16 ms median (1.83 ms P95) and cached 192-ray
probe GI took 1.17 ms median (2.06 ms P95). These are the GI passes in Indirect Only with a stable camera and light. Pixel GI
includes both ray queries, temporal accumulation, and the full-resolution bilateral resolve. BVH construction is outside the
measured frames. The selected 85 Р“вЂ” 23 floor patch under the matte sphere averaged 0.0079 linear luminance with pixel GI and
0.5892 with the probe grid.

Showcase Release and the shader variants built successfully. The isolated D3D12 GPU-based validation run switched from probes to
pixel GI and reported zero errors and warnings.

## ReSTIR GI plan

Begin after the software GI milestone.

1. Query DXR Tier 1.1 support, build BLAS for static geometry and TLAS for scene instances, and validate inline visibility against
   the software BVH on identical RSM rays. Measure acceleration-structure build and update cost separately from ray queries.
2. Trace a diffuse ray from the deferred G-buffer surface and shade the nearest hit with direct lighting, shadows and emission.
   Start with the Cornell Box ceiling light. Save the secondary hit position, normal, outgoing radiance and source solid-angle PDF.
   Verify the raw one-bounce HDR output against Cycles and test with a contributing wall outside the viewport.
3. Initialize a reservoir per GI pixel and validate final shading with reuse disabled against the raw one-bounce result. Add
   temporal reuse with motion vectors and reset checks, then spatial reuse with sample reweighting and visibility validation
   from the current receiver.
4. Add denoising and composite the result as the diffuse bounce contribution. Compare the raw trace and ReSTIR GI at the same
   fresh-ray budget. Measure full GI GPU time and memory in Release, including acceleration-structure updates, resampling and
   denoising. Use Cornell Box camera motion, a moving light and a moving occluder to check for noise, leaks and stale lighting.

The validated software GI preset serves as the runtime fallback.
Use the [ReSTIR GI paper](https://research.nvidia.com/publication/2021-06_restir-gi-path-resampling-real-time-path-tracing)
and [RTXDI integration guide](https://github.com/NVIDIA-RTX/RTXDI/blob/main/Doc/RestirGI.md) as implementation references.

## First comparison

- Boreal revision `6f6d5c4`, Release engine library, fixed-camera capture harness. RenderDoc replay confirmed a 1920 Р“вЂ” 1080 `SceneLightingHDR` target, zero diffuse IBL, and the preset camera. The local EXR and capture are under `samples/borealshowcase/build/checks/cornell-gi-baseline/`.
- Blender 5.3 used the existing reference scene and camera. EEVEE used 128 render samples and a 7 Р“вЂ” 7 Р“вЂ” 7 diffuse probe volume with 512 bake samples. The screen-space test used EEVEE Fast GI without the probe volume. The OptiX Cycles reference used 512 spp with caps of eight total, six diffuse, and four glossy bounces. The local 1920 Р“вЂ” 1080 EXRs, preview sheet, run scripts, and metadata are under `samples/borealshowcase/build/checks/cornell-gi-comparison/`.
- On a fixed 11 Р“вЂ” 11 patch near the bottom of the matte sphere at pixel `(766, 875)` from the top left, linear luminance was 0.000 in EEVEE Direct, 0.028 with screen-space GI, and 0.263 with baked probes. The Cycles one-diffuse-bounce reference was 0.126 and the multi-bounce reference was 0.308. These values characterize the tested pixels and settings.
- Moving the EEVEE point light by 0.70 m without updating the probes changed direct illumination on the right side of the matte sphere. At `(873, 820)` the direct term increased from 0.049 to 0.169. The additional baked contribution remained approximately 0.438 at both positions.
- The updated Boreal direct baseline with point shadows is under `engine/build/checks/point-shadow-bias/`. At 1920 Р“вЂ” 1080, RenderDoc verified all six slices of the 512 Р“вЂ” 512 cube and matching camera settings across four captures. Linear floor luminance at `(894, 966)` drops from 0.318 to 0 with shadows. A 0.70 m light shift moves the shadow footprint.

## Verification limits

Boreal applies a finite-radius window to point-light attenuation. The current Cycles reference uses an inverse-square point light and casts shadows from it. The Boreal baseline at `6f6d5c4` predates point-light shadows. Use the updated shadowed baseline for the first GI comparison. Use the GI-enabled minus GI-disabled difference within each renderer before comparing absolute HDR values across renderers.

The test adapter is an RTX 3070 Ti Laptop GPU. Showcase still targets 1080p at 60 FPS on its baseline hardware. A visual reference run does not establish a real-time budget.

## Continuation

The raster SSGI pass reads opaque HDR lighting and the G-buffer after Deferred Lighting.
It traces cosine-weighted directions, filters the incoming HDR with a 5 Р“вЂ” 5 kernel weighted by
surface depth and normal, then applies the receiver's diffuse reflectance. SSGI is enabled by default.
Use **Render > Passes > Screen-space global illumination > Enabled** to toggle the pass and
**Render > Debug view > Indirect Only** to inspect its output.
Use **Noise pattern** in the pass settings to compare **IGN** (the default) with **2D Blue Noise**.
Both settings rotate the ray pattern once per pixel. The 64 Р“вЂ” 64 blue-noise mask is static.
**Ray count** selects 4, 8, 16, or 32 directions. The default is 8.
**Max Trace Distance** controls the ray length with a fixed 0.10 m spacing between probes. The default is 1 m.

The 960 Р“вЂ” 540 Release comparison in Cornell Box Spheres verified exact additive HDR composition
after RGBA16F rounding. The shadowed matte sphere received a mean indirect luminance of 0.0343.
The diffuse contribution was zero on all 27,188 classified metallic sphere pixels.
D3D12 GPU validation passed toggles and resize without warnings.

In the matched 16-ray comparison at 960 Р“вЂ” 540, filtering reduced the local luminance RMS residual
across the shadowed matte sphere by 92.5%. Its mean indirect luminance remained about 0.03436.
All 27,188 classified metallic sphere pixels retained zero diffuse contribution.

At 1920 Р“вЂ” 1080 and 0 EV, the red bounce remained visible during the 0.60 m lateral pass. During the fixed-position yaw,
it faded on the tracked matte sphere as the usable red wall samples left the screen. The entire wall was off-screen at the end of the 28Р’В° yaw.

### SSGI noise pattern comparison

Both modes used the same 48 camera poses on the lateral pass in Release at 1920 Р“вЂ” 1080, 0 EV, and 16 rays. TAA and FXAA were disabled.
The IGN PNGs matched the preceding lateral pass byte-for-byte. RenderDoc confirmed identical inputs to both trace draws at frame 24.
On the same matte-sphere patch, Blue Noise decreased the raw HDR local luminance residual RMS by 3.5% and increased it by 21.4%
after spatial filtering. The residual is luminance minus the mean of its four immediate neighbors. This measurement covers one patch
in one frame. Across the pass, tracking 285 points on the matte sphere in the output PNGs gave 7.9% smaller average per-point
frame-to-frame luminance changes and 19.8% higher spatial residual RMS with Blue Noise. The frame-to-frame change of the patch mean
increased by 12.5%. The PNG analysis reconstructs approximate linear luminance and includes quantization and interpolation effects.
A live IGN РІвЂ вЂ™ 2D Blue Noise РІвЂ вЂ™ IGN settings change on the same renderer matched the corresponding reference PNG at each step.
Captures, poses, and comparison reports are under `engine/build/checks/ssgi-noise-ab/`.

The 1920 Р“вЂ” 1080 ray-count check used the midpoint from that same camera pass at 0 EV. All four presets were checked with both noise
patterns. The 16-ray PNGs matched their archived reference files byte-for-byte, including after switching back from another count.
Run logs are under `engine/build/checks/ssgi-ray-count-runtime/`.

The default was set to 8 rays with IGN after measuring both noise patterns at all four ray counts. In Cornell Box Spheres at 1920 Р“вЂ” 1080,
the live GPU median for trace plus filter was 5.27 ms at 8 rays and 9.78 ms at 16 rays. Normalized luminance RMSE relative to a 128-ray
screen-space reference was 13.81% and 9.23% on the matched camera pass. The quality reference and timing matrix are under
`engine/build/checks/ssgi-quality-bench/` and `engine/build/checks/screen-space-defaults/results/`.

### SSGI trace distance comparison

At 1920 Р“вЂ” 1080, 0 EV, 8 rays, and IGN, the 1, 2, and 3 m presets used up to 10, 20, and 30 probes per ray.
In a 5 Р“вЂ” 5 patch of floor shadow centered at `(850, 975)`, filtered linear indirect luminance was
0.00000465, 0.01320, and 0.03963 respectively. The matching Cycles EXR gave 0.08069 for one diffuse
bounce and zero direct lighting. The 1 m raw and filtered targets matched the previous capture byte-for-byte.
The capture data are under `engine/build/checks/ssgi-trace-distance/`.

### Wall bounce with full point shadows

RenderDoc confirmed 100% point shadow strength and zero direct light in the 5 Р“вЂ” 5 floor patch at `(850, 975)`.
At 1920 Р“вЂ” 1080 and 0 EV, the 8-ray, 1 m preset contributed 0.000005 linear luminance there.
The 32-ray, 3 m preset raised it to 0.04185. The lower red and green sides of the matte sphere reached 0.02319 and 0.04022.
The matching Cycles diffuse increments were 0.08069, 0.12217, and 0.14104, measured as one-bounce minus direct-only HDR.

Scene copies with each wall's diffuse color set to black separately kept the same camera, depth and normal buffers. At 32 rays and 3 m,
the red and green walls contributed 0.00132 and 0.01891 linear luminance to the floor patch. The red wall contributed 0.00206 on the red
side of the matte sphere, and the green wall contributed 0.00655 on the green side. The nearby floor patch at `(825, 963)` reached 0.35004
against 0.03051 in Cycles. Turning off the panel emission reduced that patch to 0.34299. Rejecting fully metallic hits gave 0.35004.
Keep the existing SSGI defaults for subsequent tests. Captures and HDR measurements are under `engine/build/checks/cornell-wall-bounce/`.

### SSGI flash during a lateral camera pass

A 48-frame, 0.60 m lateral pass at 1920 Р“вЂ” 1080 used 0 EV, full point shadows, 8 IGN rays, a 3 m trace range, and a 0.10 m step. SSR,
TAA, and FXAA were disabled. The floor point near `(-0.610, 0, -0.005)` had zero opaque lighting in frames 28РІР‚вЂњ30. Linear luminance
in Raw was 0.03956, 0.49964, and 0.00488. Indirect Only and Final both measured 0.11571, 0.49062, and 0.10318.

Ray 0 from neighboring floor pixel `(715, 983)` in frame 29 contributed about 57% of the spatial filter's weighted incoming luminance.
The screen-space trace read the ceiling light panel at `(959, 27)`, 2.727 m away, with incoming luminance 51.59. A triangle intersection
against the scene GLB hit the matte sphere first, 0.100 m from the ray origin. The GPU depth delta was РІв‚¬вЂ™0.023346 m at the origin and
+0.000061 m at the first marched probe, already on the sphere. Starting with `previous_in_front = false` lost that first crossing.
The trace accepted the later crossing at the ceiling panel. Captures and per-ray measurements are under
`engine/build/checks/cornell-ssgi-flash/`.

In a diagnostic shader copy, seeding the first interval with the origin probe made the same ray hit the matte sphere at `(724, 945)`.
The filtered floor luminance fell from 0.49062 to 0.01086 with identical opaque lighting inputs. This checks the cause for the selected flash.

The SSGI trace now samples the origin once per receiver pixel and shares its result across all rays. A repeat of the full 48-frame pass
matched all 187,680 tracked projection rows. RenderDoc confirmed identical opaque HDR inputs for frames 28РІР‚вЂњ30. Their Final floor luminance
changed from `0.11571 / 0.49062 / 0.10318` to `0.01320 / 0.01086 / 0.01152`.

Across 134,749 shadowed floor observations, the 99th percentile of isolated positive peaks dropped from 0.345 to 0.282. Neighborhood peaks
over 0.10 increased from 296 to 430 observations. These estimates invert tone mapping on the 8-bit output. On frame 2, RenderDoc confirmed
a remaining floor peak of 0.36860 in Indirect Only and Final, with zero opaque luminance. The neighboring frame values dropped with the fix,
which made this remaining peak stand out further. This pass verifies the original fix and still shows temporal instability. Both shader
stages compiled with Debug and Release flags. Results are under `engine/build/checks/cornell-ssgi-origin-interval/`.

### Diffuse input for SSGI

At a camera pose reconstructed from the recording of `test_pbr_material`, one SSGI ray on the green Double Sided panel read a direct GGX
highlight from the torus at `(1383, 630)`. Deferred lighting now supplies `SsgiSourceLighting`, an HDR target with diffuse direct lighting,
diffuse IBL, and emission. It is written only on frames that trace SSGI. The combined lighting target still serves the visible shading and SSR.

RenderDoc verified all four combinations of SSGI and SSR at 1920 Р“вЂ” 992 with 1 EV, 8 IGN rays, and a 1 m trace range. Green in the final HDR
panel pixel `(1171, 327)` decreased from 0.44653 to 0.19666. Torus highlight luminance was 14.95208 in both captures. A second camera pose
confirmed that a material with emission `(1, 1, 1)` contributed that emission to the SSGI source. Over five neighboring poses, the panel region
had 263 bright pixel observations more than 20 SDR green levels above their local baseline before the change and zero after it.
GPU-based validation reported zero warnings or errors in Cornell Box. In `test_pbr_material` it reported D3D12 #1358 in the mesh material
pass when sampling a texture still in `COPY_DEST`, including with SSGI disabled.
Captures and measurements are under `engine/build/checks/ssgi-diffuse-source/`.

### Temporal SSGI filtering

The spatial filter now optionally reprojects up to eight frames of indirect lighting. It rotates the ray set each frame, rejects history
with incompatible depth, normals or motion, and clamps eligible history to the current neighborhood. The temporal filter is enabled by default
and can be switched off under the SSGI pass settings. It adds one output to the existing filter draw and uses three additional full-size targets.

At 1920 Р“вЂ” 992 and 1 EV, RenderDoc measured 0.00571 versus 0.00151 RMS high-frequency HDR luminance on the static green panel in
test_pbr_material. Both variants used eight IGN rays and the same 1 m trace distance. Mean luminance was 0.02754 versus 0.02762.
The first temporal frame matched the spatial result bit for bit, including after reenabling SSGI and explicitly invalidating history.

The 48-frame Cornell Box lateral pass used 1920 Р“вЂ” 1080, 0 EV, eight IGN rays and a 3 m trace distance. The projections matched across both runs.
On the shadowed floor, mean successive-frame luminance variation dropped from 0.03772 to 0.00367 while mean luminance changed from
0.10297 to 0.10205. Those values estimate HDR luminance from the tone-mapped Indirect Only output.
Captures and measurements are under engine/build/checks/ssgi-temporal/.

### Point-shadow brightness after temporal filtering

The fixed camera at 1920 Р“вЂ” 1080 and 0 EV used 8 IGN rays and 24 warm-up frames per trace range. RenderDoc measured the center of the floor
shadow at (850, 975) before tone mapping. Direct lighting and diffuse IBL were both zero with 100% point shadow strength. Reducing strength
to 90% added 0.03128 of direct luminance to the floor but left the underside of the matte sphere at zero in Direct Only.

With full shadows, temporal SSGI measured 0.00000, 0.01363 and 0.04038 on the floor at 1, 2 and 3 m. Cycles measured 0.08069 for one
diffuse bounce. At 3 m, the lower red and green sides of the sphere reached 0.02238 and 0.03902, versus 0.12217 and 0.14104 in Cycles.
A nearby floor patch at (825, 963) already exceeded the Cycles one-bounce reference (0.05367 versus 0.03051), so a uniform gain would
increase that local error. Retain full point shadows as the baseline for a light-space diffuse bounce experiment.
Captures and measurements are under engine/build/checks/cornell-point-shadow-recheck/.


Run the occluder case before choosing temporal quality settings.

### Point Light RSM

Enable **Render > Passes > Point light RSM** in the Debug Menu. **Max RSM lights** limits the nearest shadow-casting point lights captured in PBR
mode. Fast Gather shares **Samples per pixel** across the captures. The point shadow cubemap budget also limits capture count.
It writes diffuse reflectance and normals alongside the original six 512 Р“вЂ” 512 depth faces, samples 256 equal-solid-angle directions,
and gathers one diffuse bounce. When a capture is available, this mode replaces SSGI in Final and Indirect Only. It is disabled by default.

At 1920 Р“вЂ” 1080, 0 EV and 100% shadow strength, RenderDoc verified that all six depth slices matched the depth-only capture byte for byte.
The 221 contributing samples also matched after moving the camera 0.30 m. At the original pose, linear luminance in the 5 Р“вЂ” 5 floor patch
at (850, 975) was 0.04038 with SSGI at 3 m, 0.48125 with RSM and 0.08069 in Cycles with one diffuse bounce. On the lower red and green
sides of the sphere, SSGI measured 0.02238 and 0.03902, RSM measured 0.06467 and 0.07852, and Cycles measured 0.12217 and 0.14104.

At the center floor pixel, an offline ray-triangle test against the scene GLB attributed 0.41804 of the 0.48127 to samples blocked by the
matte sphere. Masking all obstructed samples in this offline calculation left 0.05763. That capture used a gather without secondary
visibility. The RSM path excludes glossy reflection and emissive indirect lighting.

The full-resolution gather took about 6.00 ms in RenderDoc replay on the RTX 3070 Ti Laptop GPU, excluding the capture. Showcase Debug
and Release built, all new shaders compiled with both flag sets, and GPU-based validation reported no warnings or errors during RSM toggles
and resize. Captures, HDR measurements, the visibility diagnostic and the tone-matched comparison are under engine/build/checks/cornell-point-rsm/.

### Point Light RSM secondary visibility

The gather now rejects blocked segments between virtual point lights and receivers using a world-space triangle BVH without hardware ray
tracing. The BVH uses opaque imported mesh draws, including their current world transforms. Masked meshes, procedural terrain and instanced
foliage are outside the prototype's occluder set. Fixed endpoint trims of 6 mm and 12 mm were verified on the Cornell scene scale.

The fixed 1920 Р“вЂ” 1080 comparison used 0 EV, 100% shadow strength and 256 RSM directions. RenderDoc confirmed byte-identical direct shadow
cube faces and RSM samples across the visibility change. The center floor shadow patch measured 0.05961 with visibility, from 0.48125
previously and 0.08069 in Cycles. The lower red and green sides of the sphere measured 0.06249 and 0.07239, compared with 0.12217 and
0.14104 in Cycles. An independent CPU triangle test over 100 pixels matched GPU luminance within 0.000095 in all four measured patches.
Debug and Release built. D3D12 GPU validation reported no warnings or errors through transform changes, in-flight BVH replacement,
hidden geometry, mode toggles, and resize.

The gather took about 310 ms in 1080p RenderDoc replay on the RTX 3070 Ti Laptop GPU. The discrete emitters leave visible contours in the
shadow, and the full-resolution traversal is a reference experiment. The comparison and measurements are under
engine/build/checks/cornell-point-rsm-visibility/.

### Half-resolution Point Light RSM

The initial Fast Gather used half-resolution gathering and temporal accumulation by default. The Debug Menu has a
**Full-resolution reference** checkbox for the 256-candidate path. The fast gather selects eight candidates from 256, covers all
candidates over 32 frames at a stable pixel, and reprojects irradiance before applying per-pixel material reflectance during the full-size
resolve. The history rejects incompatible depth, normals and motion, and resets on changes to the point light or the occluder BVH.

A matched 1920 Р“вЂ” 1080 Release capture at 0 EV and 100% shadow strength used the same direct HDR lighting, camera, shadow cubemap and
VPL data. The median of five RenderDoc GPU replays was 309.705 ms for full RSM and 6.504 ms for fast RSM. The fast timings were 0.009 ms
for sample preparation, 6.281 ms for the 960 Р“вЂ” 540 gather and temporal accumulation, and 0.217 ms for full-size resolve.
The totals exclude the point-shadow capture and the rest of the frame.

After 128 warm-up frames, the center floor shadow averaged 0.05822 linear luminance versus 0.05961 in the full reference. A floor region's
RMS difference from the full reference fell from 0.05453 on the first frame to 0.00326 after warm-up. The lower red side of the sphere
measured 0.05436 versus 0.06249 and retained some visible noise. Captures and metrics are under engine/build/checks/cornell-rsm-fast/.

Showcase built in Debug and Release. D3D12 GPU validation passed the mode switch, light and geometry changes, explicit history reset, and
resize to odd frame dimensions, with zero warnings and errors. RenderDoc confirmed reuse across camera movement and resets after changing
the light and opaque occluder.

### RSM motion stability and indirect shadow bands

Direct Only showed a single shadow under the matte sphere in Cornell Box Spheres. The same view in Indirect Only showed concentric bands
in the fixed 256-VPL reference. The fast path now offsets emitters within their angular footprints while accumulation is active. History
reprojection checks the actual lookup bounds and weights taps by depth and normal agreement. The resolve blends a 3 Р“вЂ” 3 neighborhood
using depth and normal weights to suppress noise on compatible surfaces.

A matched 1080p camera sweep used 960 Р“вЂ” 540 gather, eight samples, 0 EV, 100% point shadows, and SSR disabled. The high-frequency
luminance error relative to the fixed-VPL reference fell from 0.00414 to 0.00248 during movement after 96 warm-up frames. The overall
moving luminance RMSE changed from 0.00655 to 0.00671. The stationary comparison showed softer bands under the sphere. Captures and
metrics are under `engine/build/checks/rsm-motion-stability/`.

### Sphere shadow terminator

The matte sphere had smooth G-buffer normals and a faceted lighting transition in full RSM with BVH visibility. The same transition was
smooth with RSM visibility disabled. A temporary 48 Р“вЂ” 24 mesh reduced the visible facets in the matched 1080p captures. The tracked
scene uses the original 24 Р“вЂ” 12 mesh with 528 triangles per sphere for the renderer-side comparison. The matched captures are under
`engine/build/checks/rsm-sphere-facets/`.

The G-buffer stores a smooth-surface offset derived from interpolated vertex tangent planes alongside the geometric normal. RSM uses a
bounded fraction of the offset to start grazing visibility rays above the rasterized face. The reconstructed receiver and the emitter
endpoint remain the inputs to the lighting calculation. This adds four bytes per pixel to the geometry target.

On the original asset, the matched full-RSM capture reduced high-frequency display-luma RMS from 0.2296 to 0.0424 on the matte sphere.
G-buffer normals, Direct Only, and Indirect Only with BVH visibility disabled matched byte for byte. The 365 Р“вЂ” 75 floor contact crop
also matched byte for byte in full RSM and in both Final captures. The comparison is under `engine/build/checks/rsm-sphere-facets/engine-tangent-origin/`.

### RSM emitter footprint visibility

RSM sample preparation now captures four nearby endpoints per virtual light. It rejects taps across depth and normal discontinuities
and falls back to the center for invalid taps. The center still provides the flux and form factor. Fast Gather estimates visibility
with one query per selected emitter and accumulates different taps over time. Full-resolution reference traces two opposing taps
per emitter to estimate partial visibility.

At 1080p, 0 EV and 100% point shadow strength, the full-reference floor crop's high-frequency display-luma RMS fell from 0.6975 to
0.5222. Four taps yielded 0.4028 but increased the median GPU replay draw time from 317.75 ms to 1165.98 ms, compared with 613.96 ms
for two taps. Fast Gather at 960 Р“вЂ” 540 and eight samples showed a subtler change, with more fine grain in the static crop. Its RSM
draws took 6.59 ms versus 6.18 ms. The measurements use five RenderDoc replays per capture. Captures and matched stills are in
`engine/build/checks/rsm-soft-visibility/`.

### Point RSM importance sampling

The prototype evaluated weighted sampling in fast Gather. Each 8 Р“вЂ” 8 Gather tile built a distribution within each stratum from the
center receiver's estimated unoccluded contribution. The distribution reserved 25% for uniform sampling, and Gather compensated by
the actual selection probability. The prototype was removed after testing. Fast Gather uses uniform stratified sampling with eight
samples by default.

Matched Cornell Box captures used 1920 Р“вЂ” 1080 at 0 EV, a 960 Р“вЂ” 540 Gather, 100% point shadows, and 96 warm-up frames. Median GPU
replay time for sample preparation, distribution building when active, Gather, and resolve was 6.56 ms for uniform 8, 6.99 ms for
weighted 8, and 4.14 ms for weighted 4 on the RTX 3070 Ti Laptop GPU. The totals exclude the point-shadow capture and other passes.
Stationary floor-contact high-frequency display-luma RMS was 0.31, 0.41, and 0.70 on the 8-bit scale, respectively. Weighted 8 had
lower high-frequency RMS on the three sampled moving frames, while weighted 4 had higher RMS than uniform 8 on all three.
RenderDoc verified positive probabilities and normalized strata in all 8,160 tiles for the observed weighted captures.
D3D12 GPU validation reported no warnings or errors while switching sampling modes and Gather resolutions at 641 Р“вЂ” 361. Captures,
GPU timings, and image measurements are under `engine/build/checks/rsm-importance/final/`.

### GPU-local Point RSM visibility buffers

The node and triangle SRVs now use DEFAULT heaps. The Direct queue copies their data from temporary upload buffers when the
visibility BVH changes. Upload staging is kept alive by the command-list pool until the submission completes, and the RSM pass
continues to retire replaced shader buffers against the frame fence.

On the RTX 3070 Ti Laptop GPU, the matched Cornell Box Gather at 960 Р“вЂ” 540, eight uniform samples, 0 EV and 100% point shadow
strength measured 6.197 ms on the UPLOAD heap and 6.198 ms on the DEFAULT heap. These are medians of 14 RenderDoc replays per
configuration after two warm-up replays per block, with the configurations replayed in both orders. The timer covers only Gather.
The measured difference was within replay variation. Both BVH buffers (61,016 bytes combined), the HDR Gather output, and the
displayed frame matched byte for byte. Showcase Release built without warnings, and D3D12 GPU validation reported no warnings or
errors when switching visibility and replacing BVH buffers across consecutive frames. Evidence is under `engine/build/checks/rsm-bvh-gpu/`.

### Checkerboard Point RSM Gather

The optional **Checkerboard** update pattern reuses reprojected irradiance on alternating Gather pixels with temporal accumulation
enabled. Reuse requires depth- and normal-compatible history with sufficient support from pixels that actually traced in the prior
frame. Pixels without usable history trace the normal sample count. Sampling advances once per frame pair to preserve the walk
through each stratum. Changing the mode resets history. The regular Gather remains the default.

The Cornell Box comparison used Release on the RTX 3070 Ti Laptop GPU, 1920 Р“вЂ” 1080 output, 960 Р“вЂ” 540 Gather, 0 EV, and 100% point
shadow strength. Median Gather-only timings from five RenderDoc replays for 4, 8, and 16 uniform samples were 3.44, 6.21, and
11.72 ms with bounce visibility and 0.15, 0.21, and 0.33 ms with it disabled. At eight samples, checkerboard changed Gather from
6.45 to 5.74 ms in the stationary capture and from 5.75 to 5.22 ms in the sampled camera-motion frame. Reuse reached 50% and 34.1%
of valid pixels. The tested stationary contact crop had slightly stronger high-frequency variation with checkerboard.

An opaque panel moved between the red wall and the matte sphere. The BVH revision reset history, so both modes traced all pixels.
The measured frame was 6.23 ms with regular Gather and 6.24 ms with checkerboard, and all three sampled display frames matched byte
for byte. Showcase Release built without warnings, and D3D12 GPU validation reported no warnings or errors through mode toggles,
camera motion, and BVH updates at 641 Р“вЂ” 361. Captures and comparison data are under `engine/build/checks/rsm-checkerboard/`.

#### Stationary Gather cost

The Release follow-up used the same Cornell Box settings at eight uniform samples. RenderDoc replayed each of two consecutive
frame phases seven times after warm-up. The table reports the mean of the two phase medians. Separate instrumented captures
counted waves with at least one valid Gather pixel entering the fresh-trace branch.

| Update pattern | Reused pixels | Waves entering fresh trace | Gather with visibility | Gather without visibility |
| --- | ---: | ---: | ---: | ---: |
| Full update | 0% | 100% | 6.51 ms | 0.206 ms |
| Checkerboard | 50% | 100% | 5.76 ms | 0.194 ms |
| Alternating 64 Р“вЂ” 16 pixel tiles | 50% | 50% | 4.00 ms | |

All valid checkerboard waves mixed fresh and reused pixels. The tile experiment kept the same traced pixel fraction with no
mixed waves and reduced Gather time by a further 30%. Disabling visibility removed about 5.56 ms from checkerboard Gather,
including the traversal and its associated shader work. These timings do not split instruction cost from memory stalls.
The tile pattern ran only in an isolated shader copy for GPU timing. Captures and replay results are under
`engine/build/checks/rsm-gather-cost/`.

#### 64 Р“вЂ” 16 tile update pattern

**Render РІвЂ вЂ™ Passes РІвЂ вЂ™ Point light RSM РІвЂ вЂ™ Update pattern** offers **Every pixel**, **Checkerboard**, and **Tiles 64x16** when
temporal accumulation is enabled. Tiles alternate in Gather coordinates and reuse only compatible history from previously
traced pixels. Missing history traces the normal sample count. Switching patterns resets history.

The comparison rendered 49 consecutive Indirect Only frames per mode from the same camera poses, with a lateral motion
of up to 0.42 m and a yaw of up to 8Р’В°. Both runs used eight samples, 1920 Р“вЂ” 1080 output, 960 Р“вЂ” 540 Gather, 0 EV,
100% point shadow strength, and bounce visibility. SSGI and SSR were off to isolate RSM. Gather timings come from
one stationary and six moving frame captures, with seven counter replays per capture and the first two discarded.

| Update pattern | Stationary Gather | Moving Gather (median) | Moving history reuse (median) |
| --- | ---: | ---: | ---: |
| Checkerboard | 5.35 ms | 5.35 ms | 34.6% |
| Tiles 64 Р“вЂ” 16 | 3.85 ms | 4.20 ms | 42.4% |

Tiles reduced Gather time by 28% in the stationary frame and 22% in the sampled motion. Both modes retained local grain
around the matte sphere and on surfaces entering the view. The comparison showed no visible tile grid. The luma change
in the cross-mode difference at nominal tile seams was within 1% of the change at adjacent rows and columns in the
central crop. The median per-frame mean absolute luma difference across modes was 0.39 on the 8-bit output scale.
The results cover this camera path. Capture files, the split-screen animation, and measurements are under
`engine/build/checks/rsm-tiles/`. Showcase Release built successfully. D3D12 GPU validation at 641 Р“вЂ” 361 reported zero
warnings or errors when switching update patterns and toggling temporal accumulation.

### Multi-light Point RSM and camera order

Cornell Box has a second, blue fill light that can be enabled under **Render > Lights > Point lights**. It starts disabled to preserve the
single-light comparison preset. At 1920 Р“вЂ” 1080, 0 EV, 100% shadow strength and half-resolution Fast Gather, the ceiling-only and fill-only
captures each used eight samples per Gather pixel. The combined capture used four samples for each light. Indirect Only showed both contributions.
With both lights enabled and **Max RSM lights** set to one, the capture matched the closer, fill-only image byte for byte.

With the point shadow budget set to one, the nearer light owned the cubemap. Moving the camera changed the selected light. Direct Only also
matched byte for byte with tiled and untiled lighting across multiple mask words. Release Showcase and Editor builds passed. D3D12 GPU
validation reported zero warnings or errors at 641 Р“вЂ” 361, including a three-light Gather and full-resolution reference capture. Evidence is
under `engine/build/checks/multi-point-rsm/`.

### SSGI elevation sampling

The Release comparison on `cornell_box_spheres` used the scene camera, 1920 Р“вЂ” 1080, 0 EV, 100% point shadow strength,
and eight IGN rays. SSR and TAA were disabled to isolate diffuse GI. Luminance is measured in linear HDR before tone mapping.
The mean in a 5 Р“вЂ” 5 floor patch centered at `(850, 975)` was 0 with direct lighting alone, 0 with SSGI at 1 m,
0.0394 with SSGI at 3 m, and 0.0571 with half-resolution RSM at eight samples. The recorded Cycles one-bounce value is 0.0807.
At `(825, 963)`, 3 m SSGI already gives 0.0554 against the recorded Cycles value of 0.0305. A single gain cannot match both patches.
The point-light attenuation difference still applies to the comparison with Cycles.

The SSGI ray sequence now shifts within the equal-area elevation strata as well as rotating in azimuth. After 128 stationary
frames at 3 m, the rear-wall strip at `x=815..1099, y=330..619` shows weaker horizontal bands. The RMS residual of its
row-mean indirect luminance against the rows 12 pixels above and below fell from 0.02684 to 0.00788. The mean dropped from
0.332 to 0.330, and direct HDR was byte-identical. Ray count, trace range, and probe spacing are unchanged.

The nine matched moving poses stepped sideways by 0.025 m and yawed by 0.7Р’В° per frame. The median RMS band residual on the
rear-wall strip at `x=825..979, y=310..604` fell from 0.03937 to 0.01127. With temporal accumulation disabled, the stationary
frame and all nine moving frames matched byte for byte in the filtered indirect target. DXC compiled with the Debug, Release,
and Deploy optimization and debug-info flags. GPU cost and the outdoor scenes remain unmeasured for this change.
The stationary and motion A/B previews are under `engine/build/checks/cornell-ssgi-elevation/`.

### Hybrid SSGI and Point RSM

**Render > Passes > SSGI > Hybrid with Point light RSM** enables the blend when both passes are active and a Point RSM capture is available.
The filtered fraction of accepted screen hits weights SSGI. Hits near the viewport boundary fade smoothly, and dark hits still count.
The composite blends the two material-weighted HDR outputs. Without a capture, SSGI supplies the result. The default is off.

The Release run used `cornell_box_spheres` at 1920 Р“вЂ” 1080, 0 EV, and 100% point shadow strength with SSR and TAA disabled.
SSGI used eight IGN rays at 3 m. RSM used eight samples, half-resolution Gather, bounce visibility, and one ceiling light.
After a 24Р’В° turn and a 0.15 m lateral move, the red wall occupied only a sliver at the left of the frame. In a 13 Р“вЂ” 13 patch on
the shaded side of the matte sphere centered at `(105, 925)`, mean linear HDR luminance was 0.00096 with SSGI, 0.05131 with RSM,
and 0.05000 with Hybrid. Red minus green was РІв‚¬вЂ™0.00057, 0.02508, and 0.02441 respectively.

| Mode | Median GPU time for the GI command lists |
| --- | ---: |
| SSGI | 14.00 ms |
| RSM | 2.41 ms |
| Hybrid | 16.44 ms |

The timing run used stationary frames on the RTX 3070 Ti Laptop GPU. The numbers exclude Point Shadow capture, Deferred Lighting,
and postprocessing. Hybrid composite took 0.07 ms. The stationary RGB samples stayed within the component-wise bounds of the two
input textures with temporal accumulation enabled and disabled. Final rendered successfully. With RSM unavailable, the largest
RGB difference from the standalone SSGI run was 0.00049 across the three saved poses. The single-light blend is an approximation.
SSGI can also capture lighting from sources outside the set of point lights selected by RSM.
The captures and timing logs are under `engine/build/checks/hybrid-gi/`.

#### Multi-light quality check

The Release checks used 1920 Р“вЂ” 1080, 0 EV, 100% point shadow strength, eight SSGI rays at 3 m, and eight half-resolution RSM samples.
SSR and TAA were disabled. The Cornell runs toggled the white ceiling light and kept the blue fill enabled. The one-light RSM budget
captured the blue fill in both runs. Subtracting the fill-only frame from the frame with both lights isolated the ceiling-light contribution.

| Cornell receiver patch | Ceiling light in SSGI, linear luminance | Ceiling light in Hybrid, linear luminance | Retained by Hybrid |
| --- | ---: | ---: | ---: |
| Rear wall | 0.34551 | 0.18142 | 53% |
| White floor | 0.11283 | 0.07173 | 64% |
| Matte sphere | 0.02607 | 0.00504 | 19% |

The matte-sphere patch covers `x=760..780, y=865..885`. With both lights captured, its total indirect luminance rose from 0.02880 to
0.08282 in Hybrid. The one-light blend attenuates the SSGI contribution from the uncaptured ceiling light even though the RSM estimate
contains only the blue fill.

In `many_lights`, the four-light RSM budget retained the same captures over the 0.65 m, 8Р’В° camera move. The far gallery crop in four
stationary frames had mean HDR luminance of 0.000408 in SSGI, 0.000065 in RSM, and 0.000099 in Hybrid. Its temporal luminance RMS was
0.000040, 0.000002, and 0.000007 respectively. Hybrid retained some local bounce and added less frame-to-frame variation than SSGI
in this crop, while the darker indirect result suppressed several distant colored accents. The differences were subtler in the combined
HDR lighting. Captures, previews and raw measurements are under `engine/build/checks/hybrid-gi-quality/`.

#### Preserve lights outside the RSM capture set

Hybrid deferred lighting splits the two SSGI source textures using the actual reflective capture set. Both contributions use the
same screen-space ray hits and surface history, with separate radiance histories. The composite adds the uncovered SSGI result
in full and blends only the covered result with Point RSM. A change in the captured set invalidates both radiance histories.
The extra targets are allocated on the first active hybrid frame.

The Cornell rerun used the one-light RSM budget and the same ceiling and fill isolation. On the matte-sphere patch, the Hybrid
ceiling-light increment went from 0.00504 before the fix to 0.02607 after it, with 0.02608 from ceiling-only SSGI. The uncovered
SSGI buffer independently measured 0.02608. The rear-wall and floor increments kept 97% and 98% of ceiling-only SSGI respectively.

The stock `village_street` run had no point lights and fell back to SSGI. Toggling Hybrid produced a maximum RGB delta of 0.000031
in the saved HDR frames. A bench-only, shadow-casting point light activated one RSM capture without editing the scene file.
Subtracting the sun-off frame isolated sunlight in SSGI and Hybrid. Across 14,561 sampled pixels where the standalone sunlight
increment exceeded 0.005, mean linear luminance was 0.018613 in SSGI and 0.018606 in Hybrid. The uncovered buffer matched the SSGI
increment at those samples. The village Final capture also ran with Hybrid and SSR active.

The Release Showcase build finished without warnings. The HDR captures, previews, and measurement script are under
`engine/build/checks/hybrid-gi-source-split/`.

#### Fixed samples per captured light

Fast Gather exposes **Samples per light** with 8, 16, and 32 samples per Gather pixel for each captured light.
Each light's pool is split into equal strata and one representative is evaluated from each stratum. Adding a light leaves the other
lights' sample counts unchanged. The light cap comes from the RSM capture limit and point-shadow cubemap budget.
Full-resolution reference still evaluates the entire candidate pool.

In Release on `many_lights`, the comparison used a stationary 1080p camera, 960Р“вЂ”540 Fast Gather, 0 EV, 100% point-shadow strength,
and temporal accumulation. Temporal variation is the luminance RMS across four HDR frames, divided by mean luminance over the
same lit region. The previous four-light capture with 8 total samples measured 3.17%.

| Samples per light | Captured lights | Samples per Gather pixel | Temporal variation | Median Point light RSM GPU time |
| ---: | ---: | ---: | ---: | ---: |
| 8 | 4 | 32 | 1.63% | 2.94 ms |
| 16 | 4 | 64 | 1.05% | 5.41 ms |
| 32 | 4 | 128 | 0.74% | 9.79 ms |
| 32 | 8 | 256 | 0.68% | 18.76 ms |

The timing covers candidate generation, Gather, and Resolve. Point-shadow capture is timed separately. The eight-light row
uses a different set of lights. Captures and analysis are under `engine/build/checks/rsm-samples-per-light/`.

#### Many Lights camera pass with 96 point shadows

The scene enables shadows on all 96 point lights and uses a 96-cubemap budget. The D3D12 DSV heap holds the six face views per
cubemap alongside other scene depth views. Deferred Lighting packs RSM membership with the per-light shadow slot.

On the RTX 3070 Ti Laptop GPU in Release, each run moved the camera 0.65 m sideways and yawed 8Р’В° over 60 frames at 1080p.
Fast Gather ran at 960Р“вЂ”540 with temporal accumulation, bounce visibility, 0 EV, and 100% point-shadow strength. All 61 camera
poses rendered 96 point shadow maps and captured the same four lights for RSM in the same order. GPU timings came from separate
passes over the same camera path with readbacks disabled. PointShadow took 2.05РІР‚вЂњ2.10 ms at the median.

The noise comparison tracks 819 continuously visible receiver points at least 16 m from the starting camera, with mean linear
luminance above 0.00005 in the 32-sample run. RMS and P95 are based on absolute luminance deltas between captures two frames apart,
normalized by mean patch luminance. The two more expensive settings reduce most small variations, while the largest changes
remain similar across all settings. Mean patch luminance stays within 0.1%.

| Samples per light | RSM median | RSM P95 | Luminance delta RMS | Luminance delta P95 |
| ---: | ---: | ---: | ---: | ---: |
| 8 | 1.47 ms | 1.65 ms | 9.73% | 7.0% |
| 16 | 2.57 ms | 2.91 ms | 9.62% | 5.2% |
| 32 | 4.44 ms | 5.15 ms | 9.54% | 3.7% |

The frame data, timings, and animated comparison are under `engine/build/checks/rsm-motion-many-lights/`. The animation adds
7 EV to the isolated indirect output for display.

#### Hybrid blend quality against Cycles

Hybrid now weights screen-space ray coverage by the estimated bounce from captured lights. The composite uses an unshadowed Lambert
estimate in the alpha channel of the existing RSM source texture to limit excessive RSM bounce. This estimate avoids transferring the
point shadow boundary into indirect lighting.

Matched Release captures at 1080p and 0 EV used 100% point-shadow strength and eight samples per captured light. The Cycles
one-bounce result was scaled to match the direct luminance on the rear wall. The table shows mean indirect luminance in linear HDR.

| Receiver patch | Previous Hybrid | Updated Hybrid | Cycles one bounce |
| --- | ---: | ---: | ---: |
| Floor under matte sphere | 0.03231 | 0.05722 | 0.06886 |
| Lower matte sphere | 0.05931 | 0.06342 | 0.10717 |
| Lit rear wall | 0.49633 | 0.25365 | 0.23669 |
| Lit floor | 0.36314 | 0.20802 | 0.19395 |

The comparison sheet and measurements are under `engine/build/checks/cornell-hybrid-mix/`. These measurements cover a static pose.

#### RSM visibility and resolve experiments

Matched Release runs at 1080p used one point light, 960 Р“вЂ” 540 Gather, temporal accumulation, 0 EV and 100% point-shadow strength.
The table compares two-frame luminance deltas on reprojected matte-sphere points during a 0.24 m, 4Р’В° camera move. GPU times
cover sample preparation, Gather and Resolve, using the median of two run medians with capture readbacks disabled.

| Samples per light | RSM GPU time | Sphere luminance delta RMS |
| ---: | ---: | ---: |
| 8 | 2.26 ms | 0.002878 |
| 16 | 3.81 ms | 0.001970 |
| 32 | 6.82 ms | 0.001366 |

Equal-area inner and outer visibility taps left the concentric bands visible in the 256-candidate reference. A 13-tap resolve
reduced sphere variation at 16 samples by 28% and increased floor variation by 37% on the moving path. Both prototypes remain
in the benchmark directory, `engine/build/checks/cornell-rsm-disk-ab/`, with the captures and measurement logs.

#### RSM candidate pool density

The same Cornell camera move compared candidate pools of 256, 512 and 1024 per light. Fast Gather used 8 or 16 candidates per
pixel at 960 Р“вЂ” 540 with temporal accumulation and 100% point-shadow strength. The 256-candidate still matched the previous capture
byte for byte. The full-resolution diagnostic evaluated each entire pool with visibility and without temporal history.

Relative to 256 candidates, 1024 reduced the full-resolution floor luminance residual after an 11 Р“вЂ” 11 box filter by 16%. The
bands are visibly softer in the diagnostic image. Fast Gather with 1024 candidates increased two-frame luminance delta RMS on
tracked sphere points by 27% at eight samples and 24% at sixteen. With 512 candidates those motion deltas were within 1% of
the 256-candidate results. The tested pool sizes were scoped to the benchmark. The matched captures, timing runs, and analysis are
under `engine/build/checks/cornell-rsm-pool-density/`.

#### RSM history length debug view

The Debug View menu displays effective Fast Gather history length from the accumulated irradiance alpha channel. Red indicates
one frame, green indicates the 32-frame cap, and black indicates unavailable history. The view uses the Gather texture directly
and draws at the current viewport size.

The matched Cornell Box run used a 256-candidate pool, eight samples, 960 Р“вЂ” 540 Gather and 100% point shadows. The median effective
length stayed at 32 on 1,872 matte-sphere points and 676 floor points, including the five percent largest luminance changes during
the camera move. The visualized history shortened along object silhouettes and newly exposed surfaces. The captures and measurements
are under `engine/build/checks/cornell-rsm-history/`.

#### Fast Gather defaults

Fast Gather defaults to the full render resolution (1920 Р“вЂ” 1080 at 1080p) and 16 samples per captured light. The Debug Menu exposes
the Gather resolution and sample count.

#### Contact-hardening direct shadows

Point-light PCSS estimates the blocker separation in the existing depth cube and filters according to the source radius in meters.
Narrow footprints use the existing PCF filter. Cornell Box Spheres authors a 0.35 m source radius for its ceiling light. Older point
lights have a zero source radius and use PCF. The Point shadows pass settings can switch all point lights to PCF for comparison.

Directional lights default to the existing PCSS implementation with a 1Р’В° angular radius. The Editor persists the selected filter
and angle. Both shadow passes offer Unfiltered for comparison. It reads one nearest depth texel per sample with the existing bias.

The Release comparison used the scene camera at 1920 Р“вЂ” 1080, 0 EV, 100% point-shadow strength, and Software Pixel GI with REBLUR.
The initial sparse PCSS filter produced visible bands. Bilinear-weighted blocker samples and 48 weighted visibility taps smooth
the transition at 0.35 m while retaining the dark floor contact under the matte sphere. At 0.70 m the near-contact area still
loses contrast. On the RTX 3070 Ti Laptop GPU, median Deferred Lighting time was 0.38 ms for PCF, 1.02 ms for the initial PCSS
and 1.77 ms for the refined PCSS at 0.35 m. With GI disabled, PCF and PCSS with a zero source radius produced identical final frames.

The Release Editor and Showcase builds, deferred lighting shader variants, and directional resolve and culling shaders passed.
Directional Unfiltered, PCF and 1Р’В° PCSS were captured in `test_pbr_material` at +1 EV. Captures and logs are under
`engine/build/checks/point-shadow-pcss/`.

### Second diffuse bounce in Software Pixel GI

The Pixel Rays settings expose one or two diffuse bounces and default to one. The second ray starts at the first hit, samples a
cosine-weighted hemisphere, and evaluates the directional light and its visibility at the second hit. The combined signal uses the
same REBLUR pass and first-hit distance as the single-bounce mode. Switching modes resets GI history.

The Intel Sponza Release comparison used one primary ray per pixel at 1920 Р“вЂ” 1080, 0 EV, and sunlight only. Under the right arch
at (902, 420), REBLUR output increased from 0.01664 to 0.02003 in linear luminance. Cycles measured 0.01766 and 0.01982 with one
and two diffuse bounces on the same patch. The second-bounce increment in Boreal exceeds the Cycles increment on this patch.
Over 96 measured frames on the RTX 3070 Ti Laptop GPU, the median GI time rose from 26.79 to 62.57 ms. The extra ray generation
and tracing took 35.25 ms, including 22.69 ms for closest hits and 11.43 ms for sun visibility. These timings come from the
engine's D3D12 timestamp queries. Single-frame PIX playback measured 47.71 and 110.55 ms for the entire GI scope, with 62.31 ms
in the second-bounce scope. The Release Showcase build and all five DXC shader variants passed. Measurements and PIX captures
are under `engine/build/checks/sponza-second-bounce/`.

### Hybrid SSGI and Software Pixel GI

The Indirect Diffuse settings expose an optional SSGI + Software GI mode. It classifies the existing cosine-weighted primary rays
against screen depth and geometric normals before Radeon Rays traversal. An accepted crossing reads diffuse, sky and emissive
radiance from the SSGI source target, and invalidates that ray for BVH traversal and sky miss shading. Unresolved rays follow the
existing software tracing path. The combined signal goes through the existing GI denoiser. Screen trace distance is configurable
from 0.2 to 3 m. The initial mode supports a single diffuse bounce with Sky Bounce enabled. Other configurations use the full
software tracing path so that multi-bounce lighting is preserved. Software GI remains the default.

The Release comparison used each scene camera at 1920 x 1080, High ray geometry LOD, one diffuse ray, one bounce and REBLUR, with
hybrid reflections enabled in all cases. The median GPU times for Indirect Diffuse (primary and surface lighting) from 30 measured
frames after 24 warmup frames were:

| Scene | Software GI | Hybrid, 1 m | Hybrid, 3 m | Active BVH primary rays saved, 3 m |
| --- | ---: | ---: | ---: | ---: |
| Intel Sponza | 41.74 ms | 41.66 ms | 41.79 ms | 5.6% |
| Village Street | 22.40 ms | 22.03 ms | 21.29 ms | 16.8% |
| Cornell Box Spheres | 8.14 ms | 8.63 ms | 9.42 ms | 36.0% |

The screen trace overhead offsets much of the saved traversal time. The additional SSGI source render target adds a small
Deferred Lighting cost, included in the raw timing logs. Final and Indirect Only captures are visually close for these viewpoints.
At 3 m, mean absolute RGB differences in Final were 0.04, 0.10 and 0.16 on the 8-bit scale, respectively. Matched camera passes
also collected timings and frame readbacks. The Release Showcase build and the compute and lighting shader variants passed.
Captures, ray counts and timing logs are under `engine/build/checks/hybrid-diffuse/`.

The D3D12 debug layer validation also passed Full, Half and Quarter resolutions with odd render dimensions, paired and independent
primary rays, three samples per pixel, and the two-bounce fallback. It reported zero errors and one existing empty descriptor
table warning (1347). GPU-based validation was disabled for this run.

### FidelityFX SSSR traversal for diffuse GI

SSGI and SSGI + Software GI expose Linear and AMD FidelityFX SSSR under Screen trace method. The hierarchical variant uses
the MIT-licensed FidelityFX SSSR traversal adapted to Boreal's finite diffuse ray segments, exact mip sizes and existing
depth and normal hit validation. Radeon Rays remains the fallback for unresolved hybrid rays. The shared screen-space depth
hierarchy is built only when requested. It conservatively reduces nearest device depth, including odd mip footprints.
The denoiser histories reset when the effective tracing method changes. Linear remains the default; its range is 0.2РІР‚вЂњ3 m.
The hierarchical range is 0.2РІР‚вЂњ20 m. The hierarchy is profiled separately under Indirect Diffuse or standalone SSGI.

Upstream: https://github.com/GPUOpen-Effects/FidelityFX-SSSR/blob/master/ffx-sssr/ffx_sssr.h

The Intel Sponza Release comparison at 1920 Р“вЂ” 1080, 0 EV, one diffuse ray, one diffuse bounce and REBLUR used the same
camera for 30 measured frames after 24 warmup frames. Hybrid reflections were enabled in every case. GI times include
the hierarchy generation, primary rays and surface lighting.

| Method | GI GPU median | Screen trace | Depth hierarchy | Active BVH primary rays saved |
| --- | ---: | ---: | ---: | ---: |
| Software GI | 41.67 ms | РІР‚вЂќ | РІР‚вЂќ | РІР‚вЂќ |
| Linear 3 m | 41.68 ms | 1.47 ms | РІР‚вЂќ | 5.6% |
| FidelityFX 3 m | 41.74 ms | 1.57 ms | 0.13 ms | 6.3% |
| FidelityFX 10 m | 39.54 ms | 2.06 ms | 0.13 ms | 12.5% |
| FidelityFX 20 m | 39.00 ms | 2.14 ms | 0.13 ms | 13.7% |

At 10 m, the mean absolute channel difference from Software GI was 0.126/255 in Final and 0.232/255 in Indirect Only.
At 20 m, these differences increased to 0.258/255 and 0.467/255. At 10 m and 20 m, matched motion-pass GI medians were
39.63 and 38.98 ms, compared with 43.55 ms for Software GI. The captures and sampled motion frames show similar visual
results, with slightly darker indirect illumination at longer ranges. These are 8-bit display-space comparisons.

The Release Showcase build and DXC variants for the depth pyramid, hybrid compute trace, standalone SSGI and SSGI + RSM
passed. The D3D12 debug layer passed Full, Half and Quarter tracing, odd viewport dimensions, shared and independent
primary rays, paired GI/specular rays, the multi-bounce fallback, Linear restoration, standalone SSGI, standalone SSGI + RSM
and viewport resize. Zero errors and the existing descriptor table warning 1347 were reported. Measurements and captures
are under `engine/build/checks/fidelityfx-ssgi/`.

GPU-based validation also passed the focused odd-resolution hybrid, paired/independent primary and standalone resize cases.
It reported zero errors, warning 1347 and warning 1044 from PointShadow ExecuteIndirect (imprecise COMMON-state tracking).

The standalone SSGI Release Cornell Box comparison used 1080p, eight rays, 0 EV and disabled specular reflections. Median
time for the SSGI trace, filter and hierarchy was 15.06 ms (Linear 3 m), 15.17 ms (FidelityFX 3 m) and 16.28 ms (FidelityFX
10 m). The hierarchical variant changes the colored bounce under the matte sphere appreciably. No speed gain was measured
for standalone SSGI on this scene. Its Final and Indirect Only captures are in the same verification directory.

### Confirmed screen hits and shared hit lighting

Two optional experiments are available in the GI settings. The first
reprojects confirmed BVH hits onto the current G-buffer using depth and
geometric normal validation. Screen lighting replaces secondary lighting
traces for the accepted hits. The second writes diffuse outgoing radiance
into a same-frame hash table keyed by triangle and a 10 cm world-space cell.
Specular hits may reuse matching entries and bypass their secondary rays.
The 36 MiB table is cleared logically each frame. The experiment supports
compatible one-bounce diffuse and specular lighting configurations.

Intel Sponza, Release, 1080p, 0 EV, one ray per pixel, one diffuse bounce,
full-resolution diffuse and specular, SSSR screen traces at 10 m. Times
are median / P95 over 20 frames following 16 warm-up frames.

| Variant | Indirect diffuse | Specular aggregate | Geometry and affected lighting aggregate |
| --- | ---: | ---: | ---: |
| Linear SSR baseline | 39.26 / 39.83 ms | 33.66 / 34.18 ms | 73.71 / 74.64 ms |
| SSSR for SSR | 39.32 / 39.66 ms | 32.89 / 33.35 ms | 73.01 / 73.75 ms |
| Confirmed screen hits | 36.92 / 37.36 ms | 33.09 / 33.51 ms | 70.84 / 71.66 ms |
| Shared hit lighting cache | 40.12 / 40.91 ms | 24.86 / 25.20 ms | 65.74 / 66.97 ms |
| All four experiments | 37.44 / 37.88 ms | 26.40 / 26.77 ms | 64.82 / 65.45 ms |

Confirmed screen reuse reduced valid diffuse bounce rays from 1,752,042
to 1,502,845 and sun rays from 806,899 to 625,148. Its primary ray count
was unchanged. The cache reduced valid specular bounce rays from 1,632,729
to 545,755 and sun rays from 851,014 to 258,115. Relative to the SSSR
case, the cache's Final mean absolute channel difference was 0.058/255.
Confirmed screen reuse slightly darkened Indirect Only by 0.460/255 mean
absolute channel difference. Combined motion captures in Cornell Box and
Village Street preserved visible geometry. The initial cache produced a jagged
reflection boundary on the Cornell Box mirror sphere. Captures and timing logs are in
`engine/build/checks/hybrid-followup/`.

Release Showcase built with the optional Brixelizer backend disabled. The
D3D12 debug layer passed odd Full, Half and Quarter dimensions, shared and
independent primary rays, paired secondary settings, one and two bounces,
runtime method changes and resize. GPU-based validation passed the same
initial resolution and method matrix with zero errors and warnings 1347
(empty descriptor table) and 1044 (indirect bindings and imprecise state
tracking). The final Release build also passed the default-enabled Hi-Z
assertion and explicit off/on switches.

### Reflection footprint validation for shared hit lighting

Isolated camera passes confirmed that the jagged reflected shadow boundary
appeared when the shared hit lighting cache was enabled. The confirmed
screen hit reuse path preserved that boundary. The cache can reuse radiance
from a different position within the same 10 cm cell, so shadow visibility
may change between the cached and requested hit points.

Specular ray generation now stores the material roughness in the existing
weight buffer. The cache query estimates the GGX lobe footprint as
`hit_distance * roughness * roughness` and only reuses radiance when that
footprint covers the cell diagonal. Other hits retain their own secondary
visibility and lighting rays. This adds no cache storage. The shared cache
is enabled by default for compatible one-bounce lighting configurations.

At 1080p and 0 EV, the Cornell Box 24-frame camera pass preserved the
reflected shadow boundary with the corrected cache. On the final sampled
frame, the fraction of Final pixels differing by more than 8/255 from the
cache-disabled path fell from 0.172% to 0.007%. In Indirect Specular
Contribution it fell from 0.190% to 0.028%. Within the 350 by 170 pixel region
around the reflected shadow boundary, Final pixels exceeding 8/255 fell
from 3,423 to 17 (5.75% to 0.03%). Captures are in
`engine/build/checks/hit-cache-quality/`.

Release at 1080p, 0 EV and one ray per pixel, with Hi-Z culling enabled in
both cases. GPU medians and P95 over 20 frames after 16 warm-up frames:

| Configuration | Indirect Specular pass, off / on | Diffuse + specular aggregate, off / on |
| --- | ---: | ---: |
| Hybrid SSGI and hierarchical SSR | 32.17 / 24.39 ms (P95 32.74 / 24.91) | 72.16 / 64.88 ms (P95 73.57 / 66.52) |
| Software GI and linear SSR | 32.18 / 24.23 ms (P95 32.48 / 24.88) | 75.64 / 68.55 ms (P95 76.51 / 71.14) |

On the default GI and reflection methods, valid specular bounce rays fell
from 1,631,655 to 572,899 and sun visibility rays from 850,125 to 271,383.
The Final mean absolute channel difference was 0.061/255 in Sponza.

Release Showcase built successfully with Brixelizer disabled. DXC, the
D3D12 debug layer and focused GPU-based validation passed the revised
cache binding, the default-enabled assertion, odd trace resolutions,
shared/independent rays, runtime cache toggles and resize. Validation
reported zero errors and the existing warnings 1347 and 1044.

### Sky bounce cache for merged paths

The frame-local Sky Bounce Cache can service the terminal environment ray
in the merged diffuse path. It claims representatives by triangle and a
12.5 cm world-space cell, traces one sky sample for each representative,
and reuses the resulting HDR radiance. Hash collisions use individual rays.
Terminal reduction writes directly into the existing bounce path buffer,
preserving throughput and radiance from earlier surface hits. The separate
four-sample sky path retains its own cache batch. Changes to the environment
or sample mode clear the representative table. Specular cache queries use
the reflection footprint guard to preserve narrow glossy lobes.

The initial implementation reused the sky cache for both diffuse and
specular terminal bounces. At 1080p on Intel Sponza, the diffuse terminal
trace fell from 13.69 to 5.63 ms, while the entire diffuse bounce stage fell
from 14.89 to 8.76 ms. The specular bounce stage rose from 4.26 to 4.82 ms
because the existing full hit lighting cache already suppressed most of the
secondary rays. The follow-up skips the extra specular sky cache passes when
the full hit lighting cache is available. The table capacity increased from
262,144 to 1,048,576 slots (10 to 40 MiB) to reduce hash collisions.

The optimized implementation was measured on the RTX 3070 Ti Laptop GPU
in Release at 1080p, 0 EV, one diffuse ray per pixel, one diffuse bounce,
full-resolution specular, linear SSR, REBLUR and the shared hit lighting
cache active. Medians / P95 over 20 frames after 16 warm-up frames:

| Stage | Sky cache off | Sky cache on |
| --- | ---: | ---: |
| Diffuse terminal trace | 14.320 / 14.707 ms | 4.243 / 4.325 ms |
| Diffuse bounce stage including cache overhead | 15.511 / 15.902 ms | 8.508 / 8.598 ms |
| Specular bounce stage | 4.407 / 4.480 ms | 4.431 / 4.554 ms |
| Diffuse and specular aggregate | 70.309 / 71.658 ms | 63.649 / 64.189 ms |

Valid diffuse terminal rays fell from 2,007,720 to 669,156. The Final
mean absolute channel difference was 0.024/255, and Indirect Only was
0.012/255. For four matched camera positions over a 24-frame pass, the
Final difference stayed within 0.264РІР‚вЂњ0.294/255. The displayed mean
brightness remained within approximately 0.04/255 of the uncached path.
A 260 by 350 pixel region beneath the right arch had Final mean luma
10.342/255 with the cache off and 10.340/255 with it on. Captures and
GPU timing logs are in `engine/build/checks/merged-sky-cache/optimized/`.
Sky Bounce Cache is enabled by default. The existing Debug Menu switch
allows runtime comparisons.

A separate Cornell Box run with the Sponza HDR environment and full hit
lighting cache disabled exercised the independent specular sky cache path.
The reflected shadow boundary remained smooth in the fixed and sampled
moving frames. Final mean absolute channel difference was 0.011/255 at
the fixed camera and 0.175РІР‚вЂњ0.265/255 during motion.

Release Showcase and all affected DXC variants passed (Brixelizer disabled
for the build). D3D12 debug layer and focused GPU-based validation covered
merged/separate paths, cache off/on, full and odd partial resolutions,
paired and independent rays, multiple samples/bounces and resize. Both
reported zero errors. Warnings 1347 and 1044 remain in the validation logs.

### Adaptive ray tracing resolution

The diffuse and specular trace resolution selectors expose Adaptive as a
separate mode. Each 2 by 2 block of the full trace grid selects one rotating
representative when all four G-buffer receivers agree in view-space depth,
shading normal and geometric normal. Specular classification additionally
checks roughness, material, base color, occlusion, specular parameters and
SSR confidence. Sharp reflections (material roughness below 0.45), mixed
SSR contributions and geometry edges retain individual rays. Partial blocks
at odd resolution edges also retain individual rays.

The GPU representative map masks unused Radeon Rays slots before traversal.
The unified diffuse sky and GI paths share the map. Reconstruction reads
the corresponding representative sky or surface radiance before NRD or
temporal-bilateral accumulation on the full trace grid. Logical ray slot
counts remain full-size; valid ray counts measure the reduction in work.
The map costs four bytes per trace pixel, approximately 7.9 MiB per channel
at 1080p. The fixed resolution selectors remain available, and the new
mode is selectable independently for diffuse and specular.

Release, Intel Sponza, RTX 3070 Ti Laptop GPU, 1080p, 0 EV, one primary ray
and one diffuse bounce, REBLUR, both lighting caches and Hi-Z enabled.
Median / P95 GPU duration for 20 measured frames after 16 warm-up frames:

| Mode | Diffuse aggregate | Specular aggregate | Affected aggregate |
| --- | ---: | ---: | ---: |
| Full / Full | 37.03 / 38.52 ms | 26.45 / 27.64 ms | 63.45 / 66.14 ms |
| Adaptive / Full | 21.75 / 22.26 ms | 28.28 / 28.72 ms | 50.05 / 50.88 ms |
| Full / Adaptive | 35.20 / 37.22 ms | 21.00 / 21.38 ms | 56.19 / 58.61 ms |
| Adaptive / Adaptive | 20.72 / 21.32 ms | 21.35 / 22.07 ms | 41.59 / 43.39 ms |
| Half / Half | 11.02 / 11.35 ms | 8.57 / 8.90 ms | 19.65 / 20.21 ms |

Valid diffuse primary rays fell from 2,064,054 to 855,345 and specular
primary rays from 1,688,339 to 1,136,425. The Adaptive/Adaptive reduction
in affected GPU time was 34.4%. The Final mean absolute channel difference
from Full was 0.493/255 for Adaptive and 0.714/255 for Half. Pixels with any
channel difference above 8/255 represented 0.027% and 0.458%, respectively.
Across four matched motion frames the Adaptive Final difference was
0.467РІР‚вЂњ0.471/255, compared with 0.802РІР‚вЂњ0.824/255 for Half. Cornell Box
retained the sharp mirror reflection, with additional diffuse noise visible
in Indirect Only. The new mode is opt-in pending further quality evaluation.
Captures and timing logs are in `engine/build/checks/adaptive-ray-resolution/`.

Release Showcase built successfully with Brixelizer disabled. DXC compiled
the two classification variants, masking, reconstruction and adaptive sky
resolve. D3D12 debug layer and GPU-based validation exercised shared and
independent rays, paired primary rays, hybrid screen tracing, multiple
samples/bounces, odd viewports and runtime mode changes. A separate debug
layer run verified Adaptive after resize from 129 by 75 to 143 by 81.
Validation reported zero errors and the existing warnings 1347 and 1044.

### Primary ray sorting

The shared Radeon Rays tracer can bucket active primary diffuse and
specular rays before closest-hit traversal. Direction mode uses 64
quantized octahedral directions. Origin + Direction mode uses an 8 by 8
by 8 grid relative to the BVH bounds, ordered by Morton code, and 16
quantized directions per cell. GPU histogram, exclusive prefix and pack
stages reuse the compaction buffers and indirect ray count. The existing
hit scatter restores each hit to its original ray slot, including misses.
Sorting is limited to primary rays. Primary-only compaction is also
available for isolating the cost of packing and scattering.

Release, Intel Sponza, RTX 3070 Ti Laptop GPU, 1080p, 0 EV, one primary
sample and one diffuse bounce, REBLUR, hybrid SSR and both lighting caches
enabled. Pairing, CSM reuse and SSGI fallback were disabled.
Median GPU durations over 20 measured frames after 16 warm-up frames:

| Resolution | Mode | Native primary traversal | Primary with overhead | Affected aggregate |
| --- | --- | ---: | ---: | ---: |
| Adaptive | Off | 14.333 ms | 14.333 ms | 41.857 ms |
| Adaptive | Primary compaction | 17.461 ms | 18.249 ms | 45.124 ms |
| Adaptive | Direction | 17.139 ms | 19.225 ms | 46.129 ms |
| Adaptive | Origin + Direction | 12.469 ms | 13.665 ms | 40.852 ms |
| Full | Off | 27.398 ms | 27.399 ms | 61.642 ms |
| Full | Primary compaction | 30.915 ms | 31.913 ms | 66.057 ms |
| Full | Direction | 30.035 ms | 32.886 ms | 67.019 ms |
| Full | Origin + Direction | 22.677 ms | 24.487 ms | 59.062 ms |

Origin + Direction reduced the primary duration by 10.6% at Full and
4.7% at Adaptive. The affected aggregate fell by 4.2% and 2.4%,
respectively. The other modes increased the measured cost. Sorting
remains opt-in pending additional scenes and GPU measurements.

Static Final mean absolute channel difference for Origin + Direction was
0.018/255 at Full and 0.025/255 at Adaptive. A synthetic GPU test with
varying rays verified exact closest-hit results, split ranges, nonzero
buffer offsets, inactive rays and zero active rays, with zero D3D12
validation errors. Motion comparisons used different accumulation
histories, so their small image differences cannot be attributed to
sorting. Captures, GPU timings and validation logs are in
`engine/build/checks/primary-ray-sorting/`.

Release Showcase built successfully (Brixelizer disabled). Runtime
validation exercised sorting mode changes, paired and independent paths,
multiple samples and bounces, hybrid rendering, and odd resolution resize.
D3D12 reported zero errors and the existing warning 1347.

#### Cross-scene sorting evaluation

A second run compared Off with Origin + Direction at the scene's saved
camera in five Showcase scenes, using Release, the RTX 3070 Ti Laptop
GPU, 0 EV, Full diffuse and specular tracing, one primary sample and
one diffuse bounce, REBLUR, hybrid SSR, the shared hit-lighting cache
and Sky Bounce Cache. The primary-only sorting path was tested with
pairing and other compaction modes disabled.

The initial continuous run was discarded for the default-setting
decision because an independent Showcase process was saturating the GPU
and triggering thermal slowdown. Once it was closed, all five scenes
completed a paired test at 1920 by 1080 and 1280 by 720. Both paths were
warmed with buffers already allocated. Each resolution used 16 adjacent
Off/On frame pairs, alternating their order, with one settling frame
per mode and 115 ms between frames to reduce thermal drift. The GPU
reported no thermal slowdown at the sampled checkpoints. Timing uses
GPU timestamps; the affected aggregate includes Indirect Diffuse,
Indirect Specular, SSR and reflection composite.

| Scene | Resolution | BVH triangles | Primary Off / On | Aggregate Off / On | Paired aggregate change | Primary wins |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Cornell Box Spheres | 1080p | 1,102 | 13.086 / 14.987 ms | 50.460 / 51.714 ms | +4.4% | 0/16 |
| PBR Test | 1080p | 7,210 | 7.588 / 10.718 ms | 46.747 / 48.603 ms | +6.9% | 0/16 |
| Village Street | 1080p | 939,482 | 19.600 / 21.911 ms | 51.056 / 52.805 ms | +5.4% | 0/16 |
| Many Lights | 1080p | 480 | 6.194 / 8.164 ms | 31.325 / 32.099 ms | +7.8% | 1/16 |
| Intel Sponza | 1080p | 3,738,846 | 35.056 / 30.717 ms | 75.827 / 71.556 ms | -5.6% | 16/16 |
| Cornell Box Spheres | 720p | 1,102 | 7.344 / 12.177 ms | 46.469 / 51.080 ms | +10.7% | 0/16 |
| PBR Test | 720p | 7,210 | 3.522 / 7.574 ms | 43.451 / 47.193 ms | +9.6% | 0/16 |
| Village Street | 720p | 939,482 | 18.710 / 21.074 ms | 47.199 / 49.326 ms | +6.5% | 0/16 |
| Many Lights | 720p | 480 | 3.865 / 8.476 ms | 34.238 / 38.845 ms | +13.5% | 0/16 |
| Intel Sponza | 720p | 3,738,846 | 34.196 / 29.772 ms | 72.082 / 67.677 ms | -5.9% | 16/16 |

Absolute durations are medians per mode. The percentage is the median
relative change within paired frames. It can differ from the ratio of
the two independent medians. The paused test controls thermal drift
and is not an FPS benchmark.

In Sponza, native 1080p traversal fell from 35.055 to 28.627 ms. In
Cornell Box it fell from 13.085 to 9.197 ms, but sorting and scatter
cost 4.701 and 0.739 ms respectively. Village Street's native traversal
increased from 19.600 to 20.114 ms. Packing contributed 4.024 ms in
Cornell Box, 2.692 ms in PBR Test and 2.589 ms in Many Lights. At 1080p
the compaction workspace requires approximately 102.8 MiB for a
single full-resolution primary ray batch. It is reused across traces.

Decision: keep Primary Ray Sorting set to Off by default. The optional
Origin + Direction mode is beneficial in Sponza at both tested
resolutions, but the other four scenes regress. Further global enablement
requires a cheaper packing path or a validated scene/workload heuristic.
The measurements are limited to the saved cameras and one GPU.
Raw timestamps, GPU activity checkpoints and the paired comparison log
are in `engine/build/checks/primary-ray-sorting/paired-scene/`.

### Hierarchical adaptive ray budget

Adaptive 2x2 keeps the existing two-by-two classifier. Adaptive 4x4
first compares all 16 receivers to one rotating representative.
Discontinuous or incomplete blocks fall back to four 2x2 blocks,
each of which can fall back to individual rays. The 4x4 test tightens
depth, shading-normal and geometric-normal tolerances. Specular also
requires roughness of at least 0.7 (0.45 at 2x2), close material and
color parameters, valid receivers, and no SSR contribution. Both
classifiers compile as separate compute pipeline variants. A 4x4
representative visits each pixel of a coherent block over 16 frames.

The existing full-resolution representative map, inactive ray masking,
shared diffuse sky/GI tracing and radiance reconstruction are reused.
Logical dispatch slots remain full-size. The receiver map still costs
four bytes per trace pixel. Diffuse and specular select the maximum
block size independently, and a mode change invalidates their
temporal histories and the diffuse sky history. Full remains the
default. The existing settings value `adaptive` selects 2x2 and
`adaptive_4x4` selects the new mode.

Intel Sponza, RTX 3070 Ti Laptop GPU, Release, 1920x1080, 0 EV,
one primary sample and one diffuse bounce, REBLUR, hybrid SSR, Hi-Z
mesh culling and both lighting caches enabled, sorting disabled.
Each case reset the histories, warmed for 32 frames and measured 24
frames. The GPU was idle before the capture with no other Showcase
running; sampled temperatures stayed below the thermal limit.

| Diffuse / specular | Valid diffuse primary | Valid specular primary | Diffuse aggregate | Specular aggregate | Affected aggregate median / P95 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Full / Full | 2,065,618 | 1,688,702 | 35.760 ms | 25.463 ms | 61.187 / 61.598 ms |
| Adaptive 2x2 / 2x2 | 856,175 | 1,136,813 | 20.603 ms | 20.881 ms | 41.532 / 41.802 ms |
| Adaptive 4x4 / 2x2 | 697,428 | 1,136,813 | 19.069 ms | 21.050 ms | 40.151 / 40.429 ms |
| Adaptive 4x4 / 4x4 | 697,428 | 1,133,964 | 19.147 ms | 21.576 ms | 40.760 / 40.965 ms |
| Adaptive 2x2 / 2x2 repeat | 856,175 | 1,136,813 | 20.809 ms | 21.156 ms | 41.992 / 42.286 ms |

The mixed 4x4 diffuse / 2x2 specular case reduced the diffuse active
primary count by 18.5% relative to 2x2, and the affected aggregate by
3.3% (34.4% relative to Full). Specular 4x4 removed only another
2,849 active rays on this camera. Its extra classification time
offset the savings, making the mixed mode faster.

Final display-space mean absolute channel differences from Full were
0.455/255 for 2x2, 0.608/255 for mixed, and 0.609/255 for both 4x4.
For Indirect Only the corresponding differences were 0.432, 0.626 and
0.626. Pixels with any Final RGB difference above 8/255 accounted for
0.022%, 0.044% and 0.044%, respectively. The repeat 2x2 Final difference
from its first run was 0.019/255. In the matched 24-frame moving test,
the affected aggregate was 62.452 ms (Full), 42.285 ms (2x2) and
41.347 ms (4x4). Final differences across the four saved motion frames
were 0.452РІР‚вЂњ0.485/255 for 2x2 and 0.610РІР‚вЂњ0.631/255 for 4x4. Static
captures and cropped comparisons show slightly softer indirect
variation on the floor in 4x4 without an obvious block boundary.

All six affected DXC shader variants and Release Showcase built
successfully (Brixelizer disabled). A focused D3D12 GPU-based validation
test read back exactly the expected 9x9 representative maps for both
diffuse and specular, all 16 phases, both adaptive block sizes,
discontinuities, sharp reflections, SSR hits and partial edges.
It verified that each representative maps to itself and reported zero
warnings and errors.

The evidence, including the Final, Indirect Only and specular
contribution montage, full-resolution Final captures, crop comparison,
matched motion frames and GPU timestamp logs, is in
`engine/build/checks/adaptive-ray-budget/`. The mixed mode is the
fastest observed configuration on this Sponza camera.

The renderer-level D3D12 GPU-based validation also passed shared and
independent primary paths, paired rays, hybrid screen tracing, multiple
samples and bounces, switching Full/2x2/4x4, and resize from 129x75 to
143x81. It reported zero errors and the existing warnings 1347 and 1044.

#### Full adaptive budget matrix in Sponza and Village Street

All nine combinations of Full, Adaptive 2x2 and Adaptive 4x4 were
measured at the saved scene cameras, in Release on the RTX 3070 Ti
Laptop GPU, 1920x1080, 0 EV. The same one-sample, one-bounce setup,
REBLUR, linear SSR hybrid, Hi-Z culling and two lighting caches were
used throughout. Sorting, compaction and batching variants were
disabled. For each case both histories were reset, 32 frames were
warmed, 24 fixed-camera frames were timed and captured, and a matched
24-frame moving pass was timed. The captured motion camera moved
sideways by 0.03 m and yawed by 0.25 degrees per frame. Final,
Indirect Only and specular contribution captures and primary-ray
counters were collected separately from the fixed-camera timings.
The before/after GPU checks and periodic samples reported no thermal
slowdown. Both scenes and all 18 combinations completed successfully.

The table gives the median affected GPU aggregate (Indirect Diffuse,
Indirect Specular, SSR and reflection composite) for fixed and moving
cameras. MAE is mean absolute RGB channel error in 8-bit Final display
space relative to the matching Full frame(s).

| Scene | Diffuse / specular | Static ms | Motion ms | Final MAE /255 | Motion mean MAE /255 |
| --- | --- | ---: | ---: | ---: | ---: |
| Sponza | Full / Full | 61.109 | 61.415 | 0.000 | 0.000 |
| Sponza | Full / Adaptive 2x2 | 57.797 | 57.288 | 0.131 | 0.135 |
| Sponza | Full / Adaptive 4x4 | 58.344 | 58.197 | 0.132 | 0.136 |
| Sponza | Adaptive 2x2 / Full | 48.024 | 48.202 | 0.428 | 0.462 |
| Sponza | Adaptive 2x2 / Adaptive 2x2 | 41.462 | 41.816 | 0.456 | 0.482 |
| Sponza | Adaptive 2x2 / Adaptive 4x4 | 42.654 | 42.634 | 0.456 | 0.482 |
| Sponza | Adaptive 4x4 / Full | 46.011 | 46.359 | 0.583 | 0.593 |
| Sponza | Adaptive 4x4 / Adaptive 2x2 | 40.734 | 41.087 | 0.609 | 0.612 |
| Sponza | Adaptive 4x4 / Adaptive 4x4 | 40.513 | 40.949 | 0.609 | 0.611 |
| Village Street | Full / Full | 40.149 | 39.004 | 0.000 | 0.000 |
| Village Street | Full / Adaptive 2x2 | 39.516 | 38.603 | 0.069 | 0.118 |
| Village Street | Full / Adaptive 4x4 | 40.148 | 39.715 | 0.069 | 0.116 |
| Village Street | Adaptive 2x2 / Full | 35.850 | 34.901 | 0.948 | 0.945 |
| Village Street | Adaptive 2x2 / Adaptive 2x2 | 34.618 | 34.204 | 0.955 | 0.957 |
| Village Street | Adaptive 2x2 / Adaptive 4x4 | 35.458 | 34.458 | 0.958 | 0.959 |
| Village Street | Adaptive 4x4 / Full | 35.199 | 35.796 | 0.983 | 0.996 |
| Village Street | Adaptive 4x4 / Adaptive 2x2 | 35.069 | 33.926 | 0.990 | 1.016 |
| Village Street | Adaptive 4x4 / Adaptive 4x4 | 35.042 | 33.826 | 0.990 | 1.014 |

Repeating the matrix's Full baseline yielded 62.853 ms in Sponza
against 61.109 ms initially and 40.643 ms in Village against 40.149 ms.
Repeating Adaptive 2x2 / 2x2 yielded 43.781 ms against 41.462 ms and
35.146 ms against 34.618 ms, respectively. Repeat Final MAE relative
to the first matching captures was at most 0.035/255. Timing drift
makes the closest cases in the sequential matrix inconclusive.

Additional balanced eight-block A/B tests used 32 warm-up and 16
timed frames per block. The median of the block medians and median
relative change within four adjacent block pairs were:

| Scene | A / B | A ms | B ms | Median paired result |
| --- | --- | ---: | ---: | --- |
| Sponza | 4x4/2x2 vs 4x4/4x4 | 40.468 | 40.838 | A faster 1.30%, four of four pairs |
| Village | 2x2/2x2 vs 4x4/2x2 | 34.664 | 34.019 | B faster 1.81%, four of four pairs |
| Village | 4x4/2x2 vs 4x4/4x4 | 34.395 | 33.955 | B faster 0.40%; timing variation includes one 37.04 ms A block |

The latter Village specular comparison is within the observed
variability. Specular 4x4 removed only 2,849 more active primary rays
in Sponza and 1,637 in Village relative to specular 2x2, while adding
approximately 0.53 and 0.27 ms of classification respectively.
Diffuse 4x4 reduced the diffuse primary count by 158,747 (18.5%) and
115,291 (14.8%) relative to 2x2.

The shared hit lighting cache accounts for part of the coupling across
the two trace channels. With Full specular and Sponza diffuse Full,
571,248 valid specular bounce rays and 269,452 sun rays were recorded.
With diffuse 4x4 the corresponding counts rose to 708,765 and
332,970 as fewer diffuse hits could populate the cache. Independent
pass savings therefore cannot be added directly.

The 4x4 diffuse / 2x2 specular combination stayed close to the Full
Final in both scenes. Its Village road and window region MAE was
0.69 and 1.17/255, with isolated specular errors of 1.05/255 and
0.49/255. The Final and specular contribution crops retained the
visible puddle shapes and window reflections. Across the sampled
motion frames the mean Final MAE was 0.612/255 in Sponza and
1.016/255 in Village. The analysis recommends 4x4 diffuse / 2x2
specular as a common performance configuration for the two scenes.
The alternative 2x2 / 2x2 is a conservative quality configuration.
The engine's Full default was retained.

Timing TSV files, the 18-row CSV including P95, individual pass
timings and ray counts, static and motion captures, the 3x3 comparison
images and finalist measurements are in
`engine/build/checks/adaptive-ray-budget/matrix/`.

#### Trace quality presets in Debug Menu

The existing Simple settings in the Software GI (pixel tracing) and
Software Specular pass windows expose a shared Trace Quality preset.
Full selects Full/Full, Quality selects Full/Adaptive 2x2, Balanced
selects Adaptive 2x2/2x2, and Performance selects Adaptive 4x4/2x2.
The tooltip shows the effective resolutions and measured Sponza and
Village Street aggregate GPU-time changes. Advanced retains the
individual trace resolution controls, including fixed resolutions.
Any other pair is displayed as Custom, derived from the current
settings without a separate preset state. Choosing a preset changes
only the diffuse and specular resolution selectors.

Release Showcase built successfully (Brixelizer disabled). An
autonomous ImGui-context test selected all four presets, verified
Custom preservation, shared state across both settings windows and
unmodified geometry LOD, ray count, bounces and ray sorting.
The Windows Computer Use runtime could not initialize, so a live
window visual check was unavailable. Test logs are under
`engine/build/checks/ray-budget-presets/`.

### Shared BVH structure and memory metrics

The GI and Software Specular pass windows expose a BVH tab with the active
hierarchy mode, revision, geometry LOD, triangle count, binary node and leaf
counts, BLAS/TLAS counts, wide node and leaf counts, record capacity, GPU
buffer sizes and D3D12 allocation sizes. The total covers the active hierarchy,
including the retained binary hierarchy, wide/packed copies and instance or
primitive remaps. Temporary build scratch is reported separately. Surface
shading data, retired hierarchies and ray buffers are outside this total.

Wide counts are read back once per completed GPU build using the existing
allocation counter plus the number of child links (compressed) or internal
nodes (uncompressed). No traversal shader changes were needed for these
structure metrics. The readback and additional counting are disabled in Deploy.

Release x64, RTX 3070 Ti Laptop GPU, LOD0, geometry-only build of the original
scene meshes with matching opaque-triangle counts:

| Scene | Mode | Binary nodes | Wide internal | Wide leaves | Allocated MiB | Build scratch MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Intel Sponza | Flat | 7,477,691 | РІР‚вЂќ | РІР‚вЂќ | 456.44 | 85.81 |
| Intel Sponza | Compressed BVH4, leaf 2 | 7,477,691 | 1,069,607 | 2,139,495 | 765.69 | 85.81 |
| Village Street | Flat | 1,878,963 | РІР‚вЂќ | РІР‚вЂќ | 114.69 | 21.63 |
| Village Street | Compressed BVH4, leaf 2 | 1,878,963 | 241,687 | 483,778 | 192.50 | 21.63 |
| Village Street | BVH4 | 1,878,963 | 470,139 | 939,482 | 175.75 | 21.63 |
| Village Street | BVH8 | 1,878,963 | 312,899 | 939,482 | 175.75 | 21.63 |
| Village Street | Mesh BLAS/TLAS | 1,879,087 | РІР‚вЂќ | РІР‚вЂќ | 118.88 | 2.75 |
| Village Street | Spatial BLAS/TLAS | 1,878,966 | РІР‚вЂќ | РІР‚вЂќ | 118.50 | 10.88 |

Compressed BVH4 used 1,069,607 of 2,492,563 reserved wide records in Sponza
(42.91%). The wide allocations occupy 309.25 MiB in addition to the
456.44 MiB binary hierarchy. The unused compressed-node record capacity is
86.85 MiB.

Release Showcase built successfully with Brixelizer disabled. The expanded
Radeon wide-BVH GPU correctness test passed all fixtures and reported zero
D3D12 errors with GPU-based validation. Both geometry-only scene tests passed. A full 1080p render of Cornell Box spheres also passed Flat and Compressed BVH4 with valid statistics.
Full-frame checks of Sponza and Village terminated after environment texture
allocation failures before the BVH was built; the cause is unconfirmed.
Artifacts are under `engine/build/checks/bvh-metrics` (geometry.log and
gpu-validation.log). The GUI was not visually verified.

### Alternate roots into shared BLAS subtrees

The experimental `spatial_alternate_roots` mode extends the existing
Spatial BLAS/TLAS packed traversal. Static BLASes expose up to 16 disjoint
subtrees selected by opening their largest remaining internal bound. The
original packed TLAS is retained, while an additional GPU-built upper tree
uses an eight-bin SAH to partition the subtree AABBs. Its children directly
reference existing packed BLAS nodes; no new triangle data is created.
Local-space instances preserve their original TLAS leaf, transform and
primitive remap, including mirrored instances. The prototype limits the
reserved upper frontier to 2,048 entries and uses the original packed TLAS
when the alternate builder cannot be used. Third-party Radeon Rays sources
and runtime remain unchanged.

The BVH tab reports alternate entry roots and upper internal nodes, with an
independent sampling toggle. The engine-owned scene traversal samples one
in 64 ray slots and accumulates visited nodes, triangle tests and instance
entries separately for closest and any-hit. Timings are measured with the
sampling shader permutation disabled. The standard DXR API does not expose
addresses of individual internal BLAS nodes; future DXR integration can
reuse the spatial grouping decisions through its own BLAS/instance creation.

Release, RTX 3070 Ti Laptop, Intel Sponza, 1920x1080, LOD0, full diffuse and
specular resolution, one diffuse ray and bounce, hybrid reflections, REBLUR,
same camera and separate processes. The baseline uses Packed BLAS Nodes
with 512K spatial clusters. Each order uses ten warmed timing frames and
eleven completed sampled counter frames.

| Mode / order | Direct GPU work ms | Traversal ms | Closest ms | Any ms | Active BVH allocated MiB |
| --- | ---: | ---: | ---: | ---: | ---: |
| Flat / first | 63.654 | 41.089 | 26.729 | 14.423 | 456.438 |
| Packed / first | 65.556 | 42.469 | 27.581 | 14.923 | 927.688 |
| Alternate / first | 63.198 | 40.053 | 24.650 | 15.463 | 927.688 |
| Packed / reverse | 65.774 | 42.850 | 27.835 | 15.079 | 927.688 |
| Alternate / reverse | 62.162 | 39.115 | 24.078 | 15.064 | 927.688 |

| Mode / order | Closest nodes per sampled ray | Any nodes per sampled ray | Estimated node visits/frame (M) |
| --- | ---: | ---: | ---: |
| Packed / first | 59.591 | 40.133 | 321.889 |
| Alternate / first | 58.000 | 40.868 | 317.711 |
| Packed / reverse | 59.591 | 40.144 | 322.003 |
| Alternate / reverse | 58.000 | 40.856 | 317.726 |

Sponza's 11 world-space BLASes produced 176 entry roots and 175 additional
internal nodes (11,200 buffer bytes). Both variants have the same D3D12
committed allocation size due to allocation granularity; the full binary
hierarchy and packed copy are retained in both. GPU traversal time decreased
5.7РІР‚вЂњ8.7% relative to Packed, while estimated total node visits decreased
approximately 1.3%. Any-hit iterations increased slightly. Final render
RGB MAE against Packed was 0.0081/255 and 0.0095/255 in the two orders;
the 99th percentile maximum RGB difference was 1/255. Flat remains the
default due to its lower allocation footprint.

The D3D12 GPU-based validation runner compares direct and compacted closest
and any-hit for world-only and mixed mirrored instances, and verifies actual
alternate root counts and sampled traversal readback. All fixtures passed
with zero D3D12 errors (gpu-validation-final.log). After separating the sampling
toggle, the final Release rebuild and Sponza control also passed (39.254 ms
traversal, 62.250 ms direct work). Logs,
render comparisons and timings are in `engine/build/checks/alternate-roots`.

### Shared BLAS GPU arena

The experimental `spatial_shared_blas` mode builds Radeon Rays geometry
directly into 256-byte-aligned ranges of one GPU buffer. Each instance carries
the BLAS byte offset. Unchanged geometry retains its arena across TLAS
rebuilds. When the unique BLAS set or its required sizes change, cached ranges
are copied into a new arena and changed BLASes are rebuilt directly there;
the previous arena is retired behind its submission fence.

The SDK accepts geometry result offsets, as verified with distinct test
geometry at offset zero and at a nonzero offset. The original SDK TLAS and
instance traversal produced incorrect intersections in the offset fixture.
The shared mode therefore constructs its own TLAS from the actual BLAS
root/subtree bounds and instance world transforms, and always uses the
engine-owned traversal. The SDK scene allocation is still used for its
instance transforms. Shared traversal preserves relative BLAS indices and
adds the instance base at load time. No full packed BLAS copy is created.
The alternate-root budget is at most 16 roots per world-space BLAS, adjusted
to a maximum of 2,048 upper entries. The original alternative and default
Flat BVH are retained.

Intel Sponza, Release x64, RTX 3070 Ti Laptop, same 1920x1080 camera, geometry
LOD0, full diffuse and specular resolution, one diffuse ray and one bounce,
hybrid reflections, REBLUR. Each timing is the median of ten warmed frames;
traversal statistics were collected separately with one sample per 64 ray slots.

| Mode / run | GPU direct work ms | Traversal ms | Closest ms | Any ms | Allocated hierarchy MiB | Estimated visits/frame (M) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Alternate roots, first | 61.876 | 38.957 | 23.986 | 15.051 | 927.688 | 317.694 |
| Shared BLAS, first | 70.312 | 47.304 | 27.277 | 20.061 | 471.000 | 337.958 |
| Alternate roots, reverse | 62.323 | 39.253 | 24.166 | 15.115 | 927.688 | 317.736 |
| Shared BLAS, repeat | 70.020 | 47.115 | 27.084 | 20.015 | 471.000 | 337.970 |

Both modes built 176 entry roots and 175 alternate TLAS internal nodes.
Shared BLAS saves 456.688 MiB (49.2% of active hierarchy allocations);
the packed node count is zero. The shared path increases sampled traversal
work and takes 20.0РІР‚вЂњ21.4% more traversal time. A separate inner BLAS loop
experiment reached 53.051 ms traversal and was reverted. The first Final
RGB comparison against Alternate Roots had MAE 0.0090/255 and P99 maximum
RGB error 1/255.

The targeted GPU-based validation test passed closest and any-hit,
direct and compacted queries, world-only and mirrored mixed instances,
root-only and alternate TLAS over suballocated BLAS, and sampled counters,
with zero D3D12 errors. The Cornell runtime motion test passed seven
geometry revisions, including a new unique BLAS set with one cached BLAS
reused during arena replacement, repeated instances and return to Flat.
The initial/final restored scene comparison with Flat had MAE 0.0188/255.
Showcase Release built with Brixelizer disabled. Evidence is in
`engine/build/checks/shared-blas` (summary.csv, offset-validation-tlas.log,
motion/run.log, and captures). The nested shader experiment is excluded
from the retained implementation.

### Direct Shared BLAS subtree references

The initial Shared BLAS path represented each selected subtree with a separate
64-byte TLAS leaf. Traversal loaded the leaf, loaded its arena offset, and
pushed a return sentinel even for geometry already in world space. Each return
also popped the sentinel. The new world-only path encodes the instance ID and
BLAS-local node index into a tagged 32-bit child reference. Child references on
both levels fit the existing traversal stack, and the BLAS offset is cached
until the instance changes. Alternate-root construction links directly to
these references and allocates only internal TLAS nodes (or a one-entry
wrapper). The original BLAS nodes with relative child indices and the SDK source are untouched.
Mixed world/local scenes and hierarchies exceeding the reference bit budget
retain the transform-aware traversal.

Intel Sponza, Release x64, RTX 3070 Ti Laptop, same 1920x1080 camera and
settings as the Shared BLAS arena comparison. Ten warmed timing frames per
run. Traversal counters were sampled in separate frames. Both runs retain
176 entry roots and 175 internal nodes, with no Packed allocation.

| Order / mode | GPU direct work ms | Traversal ms | Closest ms | Any ms | Allocated hierarchy MiB |
| --- | ---: | ---: | ---: | ---: | ---: |
| A1: Explicit shared leaves | 75.123 | 51.396 | 29.677 | 21.873 | 471.000 |
| B1: Direct shared references | 62.643 | 39.388 | 23.512 | 15.871 | 471.000 |
| B2: Direct shared references | 61.769 | 38.736 | 23.202 | 15.548 | 471.000 |
| A2: Explicit shared leaves | 70.246 | 47.290 | 27.195 | 20.056 | 471.000 |

Traversal improves by 18.1РІР‚вЂњ23.4%; direct GPU work improves by 12.1РІР‚вЂњ16.6%.
The first-run sampled visits per Closest ray are 61.73 -> 57.96;
Any visits are 43.28 -> 40.84. Estimated visits per frame are 337.64M ->
317.52M. Offset loads per sampled ray drop from 3.77 to 2.12 for Closest
and from 2.44 to 1.53 for Any (the direct path counts actual instance-offset
reloads, while the old path counts explicit instance entries). Triangle
intersection counts per sampled ray are effectively unchanged. Logical
hierarchy buffer bytes decrease by 11,264; D3D12 allocation granularity
keeps the total at 471 MiB. First-run Final RGB MAE is 0.00885/255, with
P99 maximum RGB error 1/255. These results isolate traversal changes;
register occupancy or cache throughput were not measured in this comparison.

The focused D3D12 GPU-based validation check passed closest and any-hit,
compacted and direct queries, single and multiple world-space BLAS entries,
nonzero arena offsets, mixed mirrored transforms and sampled counters, with
zero D3D12 errors. The test also verifies the root-only world-space TLAS stores
one internal node and two instance records. Evidence is in
`engine/build/checks/shared-transitions` (baseline/direct timing and repeat
runs, Final captures, measure.py and check-final.log).
Showcase Release built successfully with Brixelizer disabled.

### Shared compressed wide BLAS

`Compressed Wide BLAS/TLAS` (`spatial_shared_wide`) builds a GPU-only arena
with 64-byte compressed BVH4 nodes and 40-byte triangle records. Two-triangle
leaf clusters and singleton leaves partition the original primitives. Every
unique BLAS has a local node/triangle range; instances share those ranges.
The existing Radeon Rays binary builder and engine wide conversion are used
at construction time. The source binary arena, address maps and counters are
retired after the direct queue fence. Only the small SDK scene buffer used
for inverse transforms remains. The engine-owned TLAS is built from up to 16
wide subtree entries per static BLAS with direct tagged references. Mixed
instances transform the ray when entering a BLAS. Quantization failure is
handled conservatively by visiting all children of the affected node; an
exceptional full traversal stack restarts over packed triangle ranges.

The first comparison used the same Sponza camera, 1080p, LOD0, full diffuse
and specular resolution, one diffuse ray and one bounce, hybrid reflections,
REBLUR and Release x64 on the RTX 3070 Ti Laptop GPU. Ten warmed frames per
mode; sampled counters were recorded separately. The initial wide path
reduced node visits, but Any Hit was slower. The retained refinement uses
group-local active-ray compaction for direct Any Hit and stores the two
arena offsets in the instance header to avoid a dependent metadata read.

| Mode / run | GPU direct ms | Traversal ms | Closest ms | Any ms | Active hierarchy MiB | Visits/frame (M) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Shared binary, first | 62.386 | 39.209 | 23.384 | 15.726 | 471.000 | 317.508 |
| Shared wide, initial | 61.471 | 38.406 | 20.029 | 18.388 | 309.438 | 219.512 |
| Shared wide, refined | 57.107 | 34.344 | 19.268 | 15.057 | 309.438 | 219.506 |
| Shared binary, reverse | 61.624 | 38.539 | 23.058 | 15.502 | 471.000 | 317.527 |

The refined A/B reduces traversal by 10.9%, GPU direct time by 7.3%,
node visits by 30.9% and active hierarchy allocation by 161.562 MiB (34.3%).
The 11 unique BLASes contain 1,105,569 wide internal nodes and 2,210,462
triangle leaves, covering all 3,738,846 triangles. The arena reserves
2,492,556 wide node records to avoid a blocking allocation-size readback;
about 84.7 MiB of node capacity is unused. No binary BLAS or Packed copy is
retained. A 64 KiB SDK scene allocation, 128 KiB upper hierarchy/instance
allocation, and 14.375 MiB primitive and instance remaps are included in
the active allocation. The first and refined Final comparisons yield
mean RGB errors 0.00975/255 and 0.01213/255, respectively, and P99 maximum
RGB error of 1/255 in both. These results describe active BVH allocations;
construction temporarily needs the binary arena and conversion scratch.

The focused GPU-based D3D12 validation fixture compares closest and any-hit
with direct and compacted queries, nonzero arena offsets, mirrored transforms,
single BLAS roots and two unique geometries shared among instances. Both
validation runs reported zero D3D12 errors. Showcase Release built with
Brixelizer disabled. Evidence: `engine/build/checks/shared-wide/` (timing
runs, Final captures, measure.py, check-final.log). The mode is selectable;
compressed arena reuse across geometry revisions and exact-size arena
allocation remain follow-up work. Existing binary Shared BLAS is retained.

### Contiguous wide BLAS child ranges

The shared compressed BVH4 builder now assigns addresses from the wide parent
instead of allocating every wide node independently. A wave allocates a
contiguous node range per parent and a contiguous triangle range for its
leaf children. Each child receives its original wide address and primitive
mapping. The temporary address map covers binary leaves as well as internal
nodes, and is fence-retired. The 64-byte node layout, traversal shader,
quantized bounds, leaf size, TLAS frontier budget and active GPU arena sizes
are unchanged. Release build counters check both internal-node and triangle
child range contiguity; all 1,105,569 wide nodes in Sponza passed. The focused
D3D12 GPU validation fixture also passed with zero errors.

Same Intel Sponza camera, Release x64, 1080p, LOD0, one diffuse ray and one
bounce, full diffuse and specular resolution, hybrid reflections and REBLUR
on RTX 3070 Ti Laptop. The live runs measure ten warmed frames without
PIX capture instrumentation, reversing the run order for the second pair.

| Mode / order | GPU direct ms | Traversal ms | Closest ms | Any ms |
| --- | ---: | ---: | ---: | ---: |
| Independent allocation, first | 56.428 | 33.795 | 18.977 | 14.828 |
| Contiguous allocation, first | 56.819 | 34.083 | 19.139 | 14.926 |
| Contiguous allocation, reverse | 57.105 | 34.350 | 19.254 | 15.047 |
| Independent allocation, reverse | 58.189 | 35.151 | 19.763 | 15.411 |

PIX 2612.15 captured one warmed frame per version. Hardware counter collection
and replay timing were separate. L1 hit rate is sector-weighted; Long
Scoreboard and occupancy are weighted by EOP duration across the six
traversal dispatches, excluding parent marker timings.

| Mode | Replay EOP ms | L1 hit % | Global load hit % | Long Scoreboard % | Occupancy % |
| --- | ---: | ---: | ---: | ---: | ---: |
| Independent allocation | 57.558 | 91.698 | 92.513 | 19.182 | 50.948 |
| Contiguous allocation | 57.393 | 91.699 | 92.581 | 18.905 | 50.677 |

The live timing differences are small and change sign between runs; there is
no established traversal speedup. L1 sector traffic and hit rate are
essentially equal. Global load miss sectors decreased from 159.13M to
157.62M (-0.95%). Long Scoreboard decreased marginally, mostly in specular
closest-hit. Active allocation remained 309.438 MiB and sampled visits
remained approximately 219.5M per frame. Final RGB MAE was 0.00777/255 and
P99 maximum RGB difference was 1/255. The contiguous builder is retained to
enable compressed child references and grouped traversal stack entries.
Showcase Release built with Brixelizer disabled. DXC also compiled both
allocation and emission shaders without build statistics. Evidence is in
`engine/build/checks/contiguous-blas/`, including raw counter and timing CSVs,
`pix-dispatches.csv`, live logs, captures of Final and `check.log`. Temporary
PIX capture files were removed after successful counter export.

### Compact wide child references and quantized intersections

Shared compressed BVH4 now stores three aligned 16-byte blocks per node.
The 48-byte format has a floating-point grid origin, three power-of-two scale
exponents, packed child counts, two BLAS-local base indices, an internal-child
mask, a two-triangle leaf mask and 8-bit bounds. The base indices have 27 bits,
consistent with the validated shared reference payload. Contiguous ranges
allow reconstruction of each original child address using rank within the
masks. Build validation compares the decoded child address against the source
address for every child and checks conservative decoded bounds. An unbounded
flag preserves all child references if the quantization grid is invalid.
The original flat-wide node format remains available.

The first 48-byte implementation reconstructed world-space child bounds and
traversal time increased. The refined shader computes the ray's affine
coordinates in the power-of-two quantization grid once per node, tests the
quantized child bounds using multiply-adds, and expands the tested interval
by a conservative grid-dependent floating-point margin. It decodes the
compact child address only when the interval intersects. Non-finite grids
or parameters skip rejection. The triangle data and intersection test remain
exact. Neither implementation retains a binary BLAS copy after conversion.

Intel Sponza, Release x64, 1080p, LOD0, full diffuse/specular resolution,
one diffuse ray and bounce, hybrid reflections and REBLUR, RTX 3070 Ti Laptop.
The same camera was used, with ten warmed live timing frames per case.

| Mode | GPU direct ms | Traversal ms | Closest ms | Any ms | Allocated hierarchy MiB | Visits/frame (M) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 64-byte contiguous, first | 57.630 | 34.741 | 19.500 | 15.234 | 309.438 | 219.536 |
| 48-byte, decoded bounds | 59.822 | 36.902 | 20.980 | 15.983 | 271.375 | 221.049 |
| 64-byte contiguous, repeat | 58.322 | 35.279 | 19.781 | 15.498 | 309.438 | 219.505 |
| 48-byte, quantized intersections | 58.418 | 35.598 | 20.043 | 15.569 | 271.375 | 221.089 |

The refined format saves 38.063 MiB (12.3%) of total active hierarchy
allocations. The node buffer stride decreases by 25%. Traversal is 0.9% slower
than the contemporaneous repeat control; the small difference is within the
variation between control runs. Power-of-two scale quantization and interval
padding slightly increase node visits. Compared with the first 48-byte
variant, the refined traversal reduces time by 1.304 ms with the same arena.

PIX 2612.15 collected the six individual traversal dispatches after the
other Showcase instance closed. The first hardware capture was excluded due
to concurrent GPU activity. Replay EOP and hardware counter exports were
separate. Hit rate is sector-weighted; stall and occupancy are EOP-weighted.

| Mode | Replay EOP ms | L1 hit % | L1 sectors (M) | Global load miss sectors (M) | Long Scoreboard % | Occupancy % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 64-byte contiguous | 57.328 | 92.048 | 2138.081 | 156.868 | 18.910 | 50.662 |
| 48-byte, quantized intersections | 59.035 | 91.351 | 1857.819 | 152.193 | 15.453 | 46.650 |

L1 requested sectors decrease by 13.1%, global load miss sectors by 3.0%, and
Long Scoreboard by 3.46 percentage points. Occupancy falls by 4.01 points;
the measured data does not establish a register-allocation bottleneck. The
Final RGB MAE against the repeat 64-byte control is 0.00918/255 and P99
maximum RGB error is 1/255. All 1,105,569 wide nodes passed the compact-reference
validation. The focused fixture now also checks the exact 48-byte allocation
size and far-origin geometry at 1,048,576 world units, including mirrored
instances and direct/compacted closest and any queries. Both initial and
refined GPU-based validation runs had zero D3D12 errors. Showcase Release
built with Brixelizer disabled, and the final shader variants passed DXC.
Evidence: `engine/build/checks/compact-blas/` (live TSVs, PIX counter and
replay exports, `pix-dispatches.csv`, Final captures, `compare-final.py`,
`check-quantized.log`). Temporary PIX captures were removed. The 48-byte
format is retained for the lower memory footprint and fewer memory requests;
compressed traversal stack entries remain a separate optimization.

### Compressed traversal stack for shared BVH4

The shared compressed BLAS trace encodes two or three deferred siblings in a
single 32-bit stack entry. The unused shared-address tag identifies a group,
with a 24-bit parent reference (excluding the three child-count bits) and
three two-bit sibling slots in LIFO order. A repeated final slot marks a
two-sibling group. Popping a group reloads the parent metadata, visits the
next sibling and expands the remaining siblings into ordinary references.
If the stack has only one free entry, the remaining pair stays compressed.
Single pending children and parent references that exceed the token range
use ordinary addresses. TLAS references and the exhaustive overflow path
remain supported.

The traversal preserves the previous nearest-child selection and pending
sibling order. BLAS nodes, triangles, trace bindings and the 64-word global
scratch allocation are unchanged. The local stack uses eight words per ray
(4 KiB per 128-thread group, previously 6 KiB). The smaller local allocation
also accommodates the existing any-hit compaction permutation.

Intel Sponza, Release x64, 1080p, LOD0, one diffuse ray and one diffuse bounce,
full diffuse/specular resolution, hybrid reflections and REBLUR, RTX 3070 Ti
Laptop. Identical shader inputs, camera and benchmark binary, ten warmed
live frames per run.

| Stack encoding / LDS words per ray | GPU direct ms | Traversal ms | Closest ms | Any ms |
| --- | ---: | ---: | ---: | ---: |
| Ordinary / 12 | 58.264 | 35.470 | 19.957 | 15.484 |
| Grouped / 8 | 56.264 | 33.325 | 20.124 | 13.197 |
| Ordinary / 8 | 59.042 | 36.003 | 22.090 | 13.928 |
| Grouped / 12 | 60.389 | 37.322 | 20.824 | 16.502 |
| Ordinary / 12, repeat | 58.138 | 35.315 | 19.931 | 15.408 |
| Grouped / 8, repeat | 56.862 | 33.790 | 20.394 | 13.388 |

Grouped / 8 retained a 4.3РІР‚вЂњ6.0% traversal speedup in the repeated A/B,
with the reduction concentrated in any-hit traversal. Both the ordinary
eight-word and grouped twelve-word controls were slower. Grouped / 8 is
retained as the shared compressed BLAS traversal configuration.

PIX 2612.15 measured all six individual shared BLAS traversal dispatches.
Replay timings and hardware counters were collected separately. The
occupancy, Long Scoreboard and register count below are EOP-weighted,
and L1 hit rate is sector-weighted.

| Metric | Ordinary / 12 | Grouped / 8 |
| --- | ---: | ---: |
| Replay EOP ms | 59.066 | 55.127 |
| Occupancy % | 46.774 | 59.208 |
| Long Scoreboard % | 15.451 | 14.578 |
| Registers/thread, weighted | 60.304 | 52.233 |
| L1 hit % | 91.267 | 90.390 |
| L1 sectors (M) | 1857.262 | 1869.863 |
| Global load miss sectors (M) | 153.150 | 159.524 |
| Active lanes/warp, weighted | 5.216 | 5.149 |

Closest-hit register usage decreased from 64 to 55, and its measured
occupancy increased from 58.51% to 65.51%. Any-hit weighted occupancy
increased from 31.36% to 49.56%, with register usage decreasing from 55.45
to 48. The additional parent reloads slightly increased L1 sector traffic
and load misses; the reduction in traversal time is consistent with lower
register and shared-memory pressure and increased latency hiding.
The active hierarchy allocation remained 271.375 MiB and sampled node
visits were approximately 221.1M per frame. Final RGB MAE was 0.00965/255
with P99 maximum RGB difference of 1/255.

All 16 shader permutations passed DXC (SM 6.6, O3). The existing focused
direct/compacted closest-hit and any-hit fixture, including shared BLAS
ranges, mirrored mixed instances and far-origin geometry, passed GPU-based
D3D12 validation with zero errors. Evidence:
`engine/build/checks/compressed-stack/` (live TSVs, PIX timing/counter exports,
`pix-dispatches.csv`, Final captures and `check.log`). Temporary PIX
capture files were removed after validating the exports.

### Octant-aware shared BVH4 traversal

The experimental traversal projects each ray's direction octant onto a pair
of axes and orders the intersected child slots using a bit mask. The shared
BLAS builder orders the child pairs spatially before assigning contiguous
addresses. The first variant derives the axes from the quantization grid.
The refined variant chooses the axes from child centroid extents, packs the
axis selector into bit 27 of each base field, and skips ordering for a single
intersecting child. The 48-byte node stride, triangle records and BVH capacity
remain unchanged. Mixed instances derive the octant after transforming the
ray into BLAS space. Deferred groups store four rank bits and two octant bits
in the existing 32-bit stack entry. All intersecting children remain eligible.

Intel Sponza, Release x64, 1080p, LOD0, one diffuse ray and one bounce, full
diffuse and specular resolution, hybrid reflections and REBLUR on RTX 3070 Ti
Laptop. Each live timing is the median of ten warmed frames. The first
candidate run was excluded because Dota 2 was active on the GPU. Both the
baseline and initial octant variant were repeated after the game closed.

| Mode | GPU direct ms | Traversal ms | Closest ms | Any ms | Node visits/frame (M) | Triangle tests/frame (M) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Compressed stack, repeat control | 58.525 | 35.098 | 21.140 | 13.928 | 221.130 | 26.105 |
| Grid-axis octant | 60.171 | 36.736 | 22.618 | 14.118 | 222.287 | 27.516 |
| Packed-axis octant + single-child path | 58.615 | 35.599 | 21.820 | 13.812 | 222.098 | 26.990 |

PIX timing and hardware counters were collected separately for the six
individual shared-wide traversal dispatches. Occupancy, registers, active
lanes and Long Scoreboard are weighted by replay EOP duration.

| Metric | Control | Grid-axis octant | Packed-axis octant |
| --- | ---: | ---: | ---: |
| Replay EOP ms | 55.124 | 58.600 | 58.493 |
| Occupancy % | 58.979 | 62.982 | 63.531 |
| Registers/thread | 52.217 | 47.535 | 47.587 |
| Active lanes/warp | 5.149 | 5.378 | 5.254 |
| Long Scoreboard % | 14.579 | 12.929 | 12.940 |
| L1 hit % | 90.390 | 90.407 | 90.400 |
| L1 requested sectors (M) | 1869.862 | 1902.396 | 1894.886 |

The packed-axis variant improves occupancy by 4.55 percentage points and
reduces register allocation, while replay EOP increases by 6.1% and live
traversal by 1.4%. Closest-hit triangle tests rise from 19.140M to 20.028M
per frame. Approximate quadrant order can visit a farther child before the
closest one, delaying reduction of the ray interval. The active hierarchy
allocation stays at 271.375 MiB. The packed-axis Final comparison yields
RGB MAE 0.00797/255 and P99 maximum RGB difference 1/255.

Retain the packed-axis technique as an opt-in shader experiment with
`WIDE_OCTANT_TRAVERSAL` in `radeon_wide_bvh.hlsli`. Its default is zero
because nearest-child ordering remains faster in the measured scene. A change
to the flag requires rebuilding the shared hierarchy so its child layout
matches the selected traversal. All sixteen tracing permutations for both
settings compile and match the corresponding measured tracing DXIL binaries.
The shared build and alternate-root shaders compile for both settings.
Both the packed-axis and default modes passed the focused GPU-based D3D12
validation fixture, including mirrored mixed instances, with zero errors.
Evidence: `engine/build/checks/octant-traversal/` (live TSVs, repeated PIX
exports, Final captures, DXIL files and GPU validation logs). Temporary PIX
captures were removed after counter export.

### SAH-optimal wide BVH conversion

The shared compressed BVH4 builder now runs a bottom-up GPU dynamic program
over the existing binary hierarchy. A plan records the minimum
surface-area-weighted cost for representing each subtree with at most one,
two, three or four child references. An emitted internal node pays its
normalized surface area plus the least-cost forest of up to four children.
Forest choices compare keeping a wide node with all feasible left/right
budget splits; equal costs prefer fewer internal nodes. The default retains
maximal two-triangle leaf clusters. The optional adaptive-leaf policy also
considers splitting such clusters into singleton leaves.

The last arriving child computes its parent's plan using a globally coherent
temporary buffer, atomic child-arrival counts and device memory barriers.
The allocation shader composes the selected budget mappings up the binary
parent chain to identify the emitted wide roots. Allocation and emission
reconstruct the same selected frontier, preserving contiguous child ranges,
original primitive identities, the 48-byte node stride and the existing
trace kernels. Plan storage is 40 bytes per internal binary node of the
largest BLAS and is reused for each geometry and fence-retired. The original
arena capacity is preserved; if a plan exceeds it or is incomplete, that
geometry uses fixed-depth conversion. Build statistics report both outcomes
and verify the predicted node count and complete triangle coverage.

Intel Sponza, Release x64, 1080p, LOD0, one diffuse ray and bounce, full
diffuse/specular resolution, hybrid reflections and REBLUR on RTX 3070 Ti
Laptop. All eleven BLASes were optimized without capacity fallbacks. The
initial control run started with the GPU occupied and was excluded. Each
reported timing is the median of ten warmed frames. Node visits and triangle
tests are estimates from sampling one in 64 ray slots in separate frames.

| Mode/run | GPU direct ms | Traversal ms | Closest ms | Any ms | Visits/frame (M) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Fixed-depth, first clean control | 56.500 | 33.475 | 20.288 | 13.273 | 221.110 |
| SAH, fixed leaves | 57.123 | 33.865 | 20.508 | 13.395 | 220.146 |
| SAH, adaptive leaves | 58.604 | 33.347 | 20.223 | 13.129 | 222.199 |
| SAH, fixed leaves, repeat | 57.065 | 33.856 | 20.471 | 13.356 | 220.152 |
| Fixed-depth, repeat | 59.647 | 35.955 | 21.725 | 14.164 | 221.092 |
| SAH, adaptive leaves, repeat | 56.969 | 33.861 | 20.563 | 13.324 | 222.228 |
| SAH, fixed leaves, final build | 57.265 | 34.041 | 20.592 | 13.390 | 220.149 |

| Mode | Wide internal nodes | Leaf clusters | Triangle tests/frame (M), first clean run |
| --- | ---: | ---: | ---: |
| Fixed-depth | 1,105,569 | 2,210,462 | 26.103 |
| SAH, fixed leaves | 903,644 | 2,210,462 | 26.555 |
| SAH, adaptive leaves | 1,040,937 | 2,942,225 | 25.196 |

Fixed-leaf SAH reduces actual wide internal records by 18.3% (9.24 MiB of
occupied node records) and estimated visits by 0.43%. Allocated active
hierarchy memory remains 271.375 MiB because the arena reserves the same
2,492,556 wide node records. Adaptive leaves reduce triangle tests by 3.5%
but slightly increase visits relative to the control. Traversal timings
overlap the variation of the control; the measurements do not establish a
repeatable GPU speedup. Keep SAH with fixed leaf clusters enabled for the
smaller hierarchy; leave adaptive leaves available in the shader for
experiments. The fixed-leaf Final RGB MAE is 0.00893/255, and the adaptive
Final MAE is 0.01080/255, both with P99 maximum RGB difference 1/255.

The DP recurrence and root-budget mapping were checked against exhaustive
frontier enumeration for 150 random binary trees per leaf policy. The
focused shared BLAS GPU fixture passed both policies with zero D3D12 errors.
Showcase Release built, and the SAH initialization, planning, allocation
and emission shaders compiled with and without build statistics, as did
the existing BVH4/BVH8 and optional octant builder variants.
The final Release build and GPU fixture passed; the final Sponza run
validated all 903,644 internal records with zero incomplete or capacity
fallback plans. Final RGB MAE was 0.00944/255 with P99 maximum error 1/255.
Evidence is in `engine/build/checks/sah-wide/` (live timing TSVs, sampled
traversal logs, shader binaries and GPU validation logs).

### Depth-first shared wide BVH layout

The shared SAH BVH4 now places each contiguous child group followed by the
descendant groups of its internal children in frontier order, following the
[compressed wide BVH layout](https://research.nvidia.com/sites/default/files/publications/ylitie2017hpg-paper.pdf).
Nodes and triangles occupy separate ranges. The SAH plan reuses its arrival
counter for the subtree triangle count after completion. A GPU link pass
reuses the four completed cost words for each emitted child's wide parent
and relative node/triangle group offsets. Each offset accounts for the
parent's immediate child group and all preceding child subtrees. Allocation
accumulates these offsets along the wide parent chain to obtain disjoint
depth-first ranges without wave-dependent address allocation or a second
BVH arena. The existing wave counters still collect total counts.

Child slot order, topology, quantization, trace kernels, primitive IDs and
the 40-byte temporary plan stride are preserved. The fixed-depth fallback
continues to use the atomic allocator. The emission shader checks each
depth-first group's expected starting address in addition to the existing
compact-reference and contiguity checks.

Intel Sponza, Release x64, 1080p, LOD0, one diffuse ray and bounce, full
diffuse/specular resolution, hybrid reflections and REBLUR on RTX 3070 Ti
Laptop. Identical camera and ten warmed timing frames per run; the second
pair was run in reverse order.

| Mode/run | GPU direct ms | Traversal ms | Closest ms | Any ms | Visits/frame (M) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Wave allocation, first | 55.915 | 32.968 | 20.030 | 12.958 | 220.129 |
| Depth-first, first | 57.193 | 33.977 | 20.554 | 13.361 | 220.127 |
| Depth-first, reverse | 56.435 | 33.356 | 20.224 | 13.106 | 220.122 |
| Wave allocation, reverse | 58.903 | 35.246 | 21.382 | 13.854 | 220.128 |

PIX 2612.15 exported replay timing and hardware counters separately for
the six individual shared BLAS traversal dispatches. L1 hit rate is
sector-weighted; Long Scoreboard and occupancy are weighted by replay EOP.

| Metric | Wave allocation | Depth-first |
| --- | ---: | ---: |
| Replay EOP ms | 54.435 | 54.343 |
| L1 hit % | 91.050 | 91.233 |
| L1 global load hit % | 91.647 | 91.831 |
| L1 requested sectors (M) | 1860.856 | 1860.727 |
| Global load miss sectors (M) | 154.289 | 150.871 |
| Long Scoreboard % | 14.573 | 14.572 |
| Occupancy % | 59.125 | 59.148 |

Depth-first decreases global load miss sectors by 2.2% and improves L1
hit rate by 0.18 percentage points. Long Scoreboard is effectively
unchanged. The live GPU traversal differences change sign between runs;
PIX replay decreases by 0.17%. These results do not establish a meaningful
speedup. Retain depth-first placement for its deterministic spatial
layout and small observed reduction in cache misses. The extra link
dispatch is part of hierarchy construction; its duration was not included
in the warmed-frame comparison.

All eleven BLASes passed the layout checks; both variants contain 903,644
wide nodes and 2,210,462 leaf clusters with 271.375 MiB of allocated active
hierarchy memory. Final RGB MAE was 0.00885/255 with P99 maximum RGB
difference 1/255. The relative offset math matched recursive allocation
with complete, nonoverlapping ranges for 200 randomized BVH4 trees.
The focused GPU fixture passed with zero D3D12 errors. Showcase Release
built successfully; the DFS, atomic SAH, Deploy and optional octant
builder shader permutations compiled. Evidence is in
`engine/build/checks/depth-first-wide/` (live timing TSVs, sampled traversal
logs, PIX hardware and EOP CSVs, Final captures, GPU validation logs).

### Local binary treelet optimization

Radeon Rays 4.1 already performs its own seven-frontier restructuring for
the default build flags, using three iterations starting with a minimum of
64 primitives per treelet. The engine adds a complementary bottom-up pass
over every internal node of the temporary binary BLAS, before the SAH-wide
conversion. It follows the local restructuring approach in
[Fast Parallel Construction of High-Quality Bounding Volume Hierarchies](https://research.nvidia.com/publication/2013-07_fast-parallel-construction-high-quality-bounding-volume-hierarchies).

The pass expands the largest available internal bound until the treelet
has up to four frontier subtrees. It enumerates all three or fifteen
binary topologies for three or four frontier roots respectively, selecting
the minimum sum of newly formed internal AABB surface areas. A topology
is rewritten only for a strict cost reduction. Removed internal records
are reused in place; the root, primitive vertices and IDs are preserved,
and all affected parent links and child bounds are updated.

An initialization dispatch stores each original leaf-child count above the
atomic arrival bits in the existing address scratch buffer. The last
arriving child owns the parent; globally coherent UAVs and device memory
barriers order the subtree writes. The immutable initial count also protects
against late-starting threads seeing a previously restructured node. The
existing temporary binary arena is transitioned to UAV for the pass and
returned to SRV for wide conversion. No vendor source was edited and no
additional permanent hierarchy allocation is required.

Intel Sponza, Release x64, 1080p, LOD0, one diffuse ray and bounce, full
diffuse/specular resolution, hybrid reflections and REBLUR on RTX 3070 Ti
Laptop. Both modes use SAH with fixed leaf clusters and depth-first layout.
Each run reports median timings of ten warmed frames. Visits and triangle
tests are estimates from separate frames sampling one in 64 ray slots.
The second pair was run in reverse order.

| Mode/run | GPU direct ms | Traversal ms | Closest ms | Any ms | Visits/frame (M) | Triangle tests/frame (M) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Existing SDK build, first | 55.331 | 32.463 | 19.655 | 12.804 | 220.133 | 26.555 |
| Additional treelet pass, first | 54.305 | 31.440 | 18.967 | 12.507 | 215.634 | 26.393 |
| Additional treelet pass, reverse | 54.267 | 31.440 | 18.973 | 12.469 | 215.641 | 26.392 |
| Existing SDK build, reverse | 55.660 | 32.745 | 19.829 | 12.923 | 220.114 | 26.553 |

All eleven BLASes completed the treelet pass with 1,078,457 restructures
in both runs. Actual wide internal records decreased from 903,644 to
866,443 (-4.12%), and leaf clusters from 2,210,462 to 2,119,273. Active
allocation remained 271.375 MiB. Estimated node visits decreased by 2.04%
and triangle tests by 0.61%. Closest-hit visits per sampled ray decreased
from 40.637 to 39.669; any-hit visits from about 27.61 to 27.26.
Live traversal improved by 3.15РІР‚вЂњ3.99% and direct GPU time by 1.85РІР‚вЂњ2.50%.
Retain one additional pass by default. The construction pass is outside
these warmed-frame timings.

Final RGB MAE was 0.00783/255 and P99 maximum RGB difference was 1/255.
The local SAH cost solver matched exhaustive binary topology enumeration
for 400 randomized three- and four-frontier treelets. A focused GPU
fixture constructs a crossed four-triangle binary tree and verifies that
the shader reconstructs the optimal neighboring pairs, completes exactly
one rewrite and preserves primitive data and parent links. The fixture
and existing shared BLAS tests passed with zero D3D12 errors. Showcase
Release built successfully; initialization and optimization shaders
compiled with and without build statistics. Evidence is in
`engine/build/checks/treelet-optimization/` (live TSVs, sampled traversal
logs, Final captures, shader binaries and GPU validation logs).

### Shared wide BLAS memory compaction

The builder reserves a conservative node capacity for every unique BLAS.
Its allocation counters provide the emitted node counts after the direct
queue build fence completes. The engine computes compact prefix offsets,
copies each used node range and the existing contiguous triangle region to
a smaller GPU-local arena, and uploads the corresponding instance offsets.
The BLAS-local child addresses, triangle indices and TLAS references remain
valid. The old arena, instance records and temporary geometry metadata are
retired behind the copy submission fence. Singleton triangle clusters need
no wide node record. The build counters and compaction also operate in Deploy.

This is a one-time operation per constructed hierarchy. The initial arena
remains available if a compact allocation fails, and compaction can retry
after another direct submission. The copy temporarily needs the new arena
in addition to the original. Construction and the one-time copy are outside
the warmed-frame timing comparison.

Intel Sponza, Release x64, 1080p, same camera and settings as the preceding
treelet experiment. RTX 3070 Ti Laptop, LOD0, one diffuse ray and bounce,
full diffuse/specular resolution, hybrid reflections and REBLUR. Each run
reports ten warmed-frame medians, with sampled traversal visits collected in
separate frames. The second pair was run in reverse order.

| Mode/run | GPU direct ms | Traversal ms | Closest ms | Any ms | Visits/frame (M) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Reserved arena, first | 53.776 | 31.045 | 18.754 | 12.307 | 215.653 |
| Compacted arena, first | 54.329 | 31.454 | 18.960 | 12.504 | 215.646 |
| Compacted arena, reverse | 54.123 | 31.316 | 18.874 | 12.436 | 215.648 |
| Reserved arena, reverse | 54.424 | 31.543 | 19.024 | 12.500 | 215.644 |

| Memory metric | Reserved | Compacted |
| --- | ---: | ---: |
| Actual wide internal nodes | 866,443 | 866,443 |
| Reserved node records | 2,492,556 | 866,443 |
| Wide BLAS allocated MiB | 256.8125 | 182.3125 |
| Active hierarchy allocated MiB (including TLAS and remaps) | 271.375 | 196.875 |

Active GPU hierarchy allocation decreases by 74.5 MiB (27.45%) and the
unused node capacity is eliminated. Traversal timings change sign between
the two comparisons, and the mean of their medians differs by +0.29%.
Node visits are effectively unchanged. Final RGB MAE is 0.00800/255 with
P99 maximum RGB difference 1/255. Keep compaction enabled to reduce memory.
The temporary copy peak and construction-time overhead were not measured.
Showcase Release built and ran successfully. The changed D3D12 translation
unit passed a Deploy syntax check. Focused GPU validation covered shared
BLAS offsets, mixed and mirrored instances, distant coordinates and
singleton triangle-only arenas with zero D3D12 errors.
Evidence is in `engine/build/checks/bvh-memory-compaction/`.

### Spatial splits for compressed wide BLAS

The optional `Compressed Wide SBVH` mode adds an engine-owned CPU binary
builder for the static spatial BLAS clusters. It compares binned object SAH
splits with spatial planes where the object split leaves overlapping bounds.
The spatial candidate estimates the cost of the two clipped ranges, then
clips crossing triangle references against their spatial cells. Duplicated
references retain the complete source triangle and its original primitive ID
so closest-hit barycentrics and the material remap remain valid. The budget
limits additional references to 12.5% per static BLAS. Moving and instanced
meshes retain the existing Radeon Rays build path. Both paths feed the same
treelet, SAH wide conversion, depth-first layout and memory compaction.

Intel Sponza, Release x64, 1080p, RTX 3070 Ti Laptop, same camera and settings
as the preceding memory compaction experiment. Both variants use one diffuse
ray and bounce, full diffuse/specular resolution, LOD0, hybrid reflections,
REBLUR and ten warmed frames per run. Visits and triangle tests are estimated
from separate frames sampling one in 64 ray slots. A separate control links
the same CPU builder with a zero extra-reference budget to isolate spatial
splitting from the replacement of the original binary builder.

| Mode/run | GPU direct ms | Traversal ms | Closest ms | Any ms | Visits/frame (M) | Triangle tests/frame (M) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Existing shared wide, first | 53.990 | 31.198 | 18.829 | 12.385 | 215.627 | 26.391 |
| SBVH, first | 55.830 | 30.737 | 18.680 | 12.059 | 211.269 | 24.184 |
| SBVH, reverse | 52.903 | 30.099 | 18.270 | 11.844 | 211.275 | 24.185 |
| Existing shared wide, reverse | 54.886 | 31.940 | 19.259 | 12.664 | 215.640 | 26.393 |
| CPU object SAH, zero split budget | 55.460 | 32.621 | 20.308 | 12.337 | 225.624 | 25.902 |

| Metric | Existing shared wide | CPU object SAH | SBVH |
| --- | ---: | ---: | ---: |
| Triangle references | 3,738,846 | 3,738,846 | 4,010,148 |
| Actual wide internal nodes | 866,443 | 818,400 | 890,821 |
| Active allocated hierarchy MiB | 196.875 | 194.6875 | 208.375 |

All eleven static BLASes completed wide conversion and passed its compact
child-reference checks. Spatial splitting generated 271,302 additional
references (+7.26%) across 8,518 spatial splits. Compared with the original
compressed wide hierarchy, the mean of the paired traversal medians improves
by 3.64%, estimated node visits decrease by 2.02% and triangle tests by 8.37%.
Relative to the CPU object SAH control, the SBVH visits decrease by 6.36% and
the measured traversal median improves by approximately 6.75%. Active
hierarchy allocation increases by 11.5 MiB (+5.84%) over the original mode.
The paired direct-frame medians differ by only 0.13% on average, and their
differences change sign. The first frame takes longer with the CPU builder;
the warmed-frame timings exclude construction. Final RGB MAE is 0.00978/255
and P99 maximum RGB difference is 1/255. Keep SBVH selectable while retaining
the existing default due to the small complete-frame gain and build overhead.
After reducing temporary CPU storage and adding finite-position validation,
the final Release build reproduced the same 890,821 internal nodes,
4,010,148 references and 208.375 MiB allocation. The confirmation run measured
31.182 ms of traversal, 56.512 ms of direct GPU work and 211.288M visits.
Focused GPU validation also passed a 68-triangle fixture with 72 references
and four spatial splits, including original primitive/barycentric comparisons
in both direct and compacted traces. No D3D12 errors were reported. The three
changed rendering translation units passed the Deploy syntax check.
Evidence is in `engine/build/checks/spatial-splits/`.

### Capture-driven shared-wide traversal arithmetic

The optimized hierarchy remains the experiment target. In the fresh Intel
Sponza Release 1080p run, Flat BVH measured 40.754 ms of traversal and
63.264 ms of direct GPU work, while Shared Compressed BLAS measured 31.355
and 54.132 ms. A current PIX capture attributes the six shared-wide traversal
dispatches to approximately 52.779 ms of replay EOP, weighted occupancy of
59.08%, about five active lanes per warp instruction, 14.58% Long Scoreboard
and 90.98% weighted L1 hit rate. The capture reports 14.04M shared-memory bank
conflicts. Replay time and live frame time are measured separately.

Several limited shader-only experiments were staged against the same scene,
camera, 1080p resolution, one diffuse ray and bounce, full diffuse and specular
resolution, hybrid reflections, REBLUR and the compacted shared wide BVH.
The table contains ten warmed-frame medians. The same-code control repeated
after the initial stack experiments exhibited GPU frequency variation.

| Variant | GPU direct ms | Traversal ms |
| --- | ---: | ---: |
| Existing shared wide, first | 54.132 | 31.355 |
| Transposed local stack | 55.730 | 32.592 |
| Transposed local and global stack | 55.302 | 32.242 |
| Compress pending groups only when a local-stack spill is possible | 55.715 | 32.455 |
| Precomputed triangle edges | 55.412 | 32.270 |
| Near/far packed bounds selected by ray direction, first | 53.596 | 30.724 |
| Near/far packed bounds selected by ray direction, confirmation | 53.526 | 30.622 |
| Existing shared wide, confirmation | 54.681 | 31.767 |
| Existing shared wide, additional control | 58.144 | 34.391 |

Retain only direction-selected bounds from these experiments. Previously,
each child decoded minimum and maximum coordinates, evaluated the ray-space
interval, and selected the near and far endpoints. The retained shader uses
the sign of the ray-space grid step to select the packed near/far coordinates
once per node. All children then decode and evaluate those endpoints directly.
The conservative floating-point margin, closest-child ordering, unbounded
fallback, hierarchy layout and triangle intersection are preserved.

The two paired live medians average 31.561 versus 30.673 ms traversal
(-2.81%) and 54.407 versus 53.561 ms direct work (-1.55%). PIX replay for the
same six dispatches measures 52.779 versus 51.245 ms (-2.91%). L1 hit rate
changes from 90.98% to 91.22%, and global load requests are effectively
unchanged. Shared-memory wavefronts decrease from 159.29M to 145.66M while
register count increases on the Any Hit permutations and weighted occupancy
changes from 59.08% to 58.32%. The result demonstrates a small arithmetic
improvement while the original memory and divergence bottlenecks remain.

The confirmation Final RGB MAE is 0.00860/255 and the P99 maximum RGB
difference is 1/255. Two captures of the original shader alone differ by
0.00779/255 MAE. The sampled node visits and triangle test counts are stable.
The Final comparison against Flat BVH is also within 1/255 at P99. Focused
D3D12 GPU-based validation, including the SBVH fixture, passed with zero
errors, and all 32 shared-wide shader permutations compiled with DXC SM 6.6
and HLSL 2021 at O3. Evidence, including both fresh PIX captures, timing and
hardware-counter exports, Final images and the comparison, is in
`engine/build/checks/traversal-code-review/`.

### BVH mode selection and proposed cleanup

All ten selectable BVH modes were run in the current Release renderer on
Intel Sponza and Village Street at 1080p, LOD0, one diffuse ray and bounce,
full diffuse/specular resolution, hybrid reflections and REBLUR. The
Compressed BVH4 leaf settings of one and two triangles were measured
separately. Each measurement is a median of ten warmed frames. The six
finalists were repeated in reverse mode and scene order; the table averages
their two medians. Other entries are the single-run medians. All requested
modes were active, and the Final P99 maximum RGB difference relative to Flat
was 1/255 in both scenes. Memory is active GPU hierarchy allocation.

| Mode | Sponza direct ms | Sponza traversal ms | Sponza MiB | Village direct ms | Village traversal ms | Village MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Flat | 63.75 | 41.16 | 456.44 | 41.40 | 23.64 | 114.69 |
| Mesh BLAS/TLAS | 108.58 | 83.78 | 472.56 | 57.08 | 38.89 | 118.88 |
| Spatial BLAS/TLAS | 67.14 | 44.15 | 471.19 | 43.05 | 24.69 | 118.50 |
| BVH4 | 56.38 | 33.52 | 699.06 | 40.05 | 22.30 | 175.75 |
| BVH8 | 65.20 | 42.24 | 699.06 | 45.54 | 27.74 | 175.75 |
| Compressed BVH4, leaf 1 | 49.70 | 27.14 | 623.00 | 36.90 | 19.26 | 156.62 |
| Compressed BVH4, leaf 2 | 49.68 | 26.95 | 765.69 | 36.24 | 18.60 | 192.50 |
| Alternate-root BLAS/TLAS | 64.17 | 40.70 | 927.69 | 38.85 | 20.16 | 233.25 |
| Shared BLAS/TLAS | 63.82 | 40.31 | 471.00 | 39.53 | 21.45 | 118.56 |
| Compressed Wide BLAS/TLAS | 55.93 | 32.46 | 196.88 | 37.17 | 19.34 | 49.88 |
| Compressed Wide SBVH | 53.75 | 30.48 | 208.38 | 35.41 | 17.52 | 54.88 |

The transform fixture moved model node 125 in Sponza after promoting its
geometry to individual instances. Three subsequent updates were measured in
a synchronous render-and-wait harness. Shared BLAS/TLAS reused all 39 BLASes
on each subsequent update. Compressed Wide BLAS/TLAS rebuilt all 39. Median
wall time / direct GPU work was 377.701 / 97.395 ms for Shared BLAS/TLAS,
1088.254 / 165.636 ms for Compressed Wide BLAS/TLAS, 429.672 / 116.763 ms for
Flat and 418.276 / 103.738 ms for Compressed BVH4. These timings include the
geometry update and rendering work. The compressed shared path needs a
persistent BLAS cache before it can replace the dynamic shared path.

Recommended consolidation, pending the user's decision:

- Retain Flat as the SDK reference and fallback. Retain Compressed Wide
  BLAS/TLAS as the primary memory-efficient mode. Retain Compressed BVH4 as
  the performance reference while investigating its approximately 6 ms
  Sponza direct-frame advantage. Prefer its one-triangle leaf setting for
  Sponza due to the 142.69 MiB allocation saving.
- Keep Shared BLAS/TLAS temporarily until the compressed shared mode can
  reuse unchanged BLASes after a transform edit.
- Retire the selectable Mesh BLAS/TLAS, Spatial BLAS/TLAS, uncompressed
  BVH4/BVH8 and Alternate-root BLAS/TLAS modes. Their shared geometry,
  instance, alternate-root and suballocation functionality is still needed
  by the retained paths and should be preserved.
- Consider retiring the separate SBVH CPU builder for the streamlined
  software-to-DXR workflow. It improves direct GPU work over Shared Wide by
  approximately 2.18 ms in Sponza and 1.76 ms in Village, but adds a long
  synchronous build and a separate builder implementation. The Sponza first
  frame with SBVH was 14.0РІР‚вЂњ17.2 seconds in this switching harness.

Evidence: `engine/build/checks/bvh-mode-selection/`, including TSV timings,
Final captures, memory/active mode logs and the transform update case.

### 2026-12-18 РІР‚вЂќ BVH mode consolidation

The approved four modes remain selectable: Flat BVH, Compressed BVH4,
Shared BLAS/TLAS, and Compressed Wide BLAS/TLAS (the default). Removed
standalone mesh and spatial TLAS paths, uncompressed BVH4/BVH8, packed
alternate-root traversal, and the CPU spatial-split builder. Shared spatial
clustering, alternate-root construction, transform support, binary arena reuse,
compressed wide planning, treelet optimization, depth-first layout and memory
compaction remain part of the retained implementations. Legacy settings map to
the nearest retained mode. An explicit Flat selection stays available.

Verification after consolidation: Showcase Release x64 built successfully.
The modified BVH translation units passed Deploy syntax checks. The full
`radeonwidebvhcheck` GPU test passed with GPU-based validation and zero D3D12
errors, including 65,537 triangles, all flat compressed leaf budgets, mixed
transforms, suballocated BLAS offsets, and singleton instances. Twelve
representative shader permutations compiled with DXC. All four requested
modes ran on both scenes without a mode fallback. Final RGB differences
relative to Flat had a 99th-percentile maximum channel error of one 8-bit
level in both scenes.

Release 1920x1080, fixed camera, median direct GPU work across ten warmed
frames; memory is BVH GPU allocation, excluding transient build resources:

| Mode | Intel Sponza GPU (ms) | Intel Sponza BVH (MiB) | Village Street GPU (ms) | Village Street BVH (MiB) |
| --- | ---: | ---: | ---: | ---: |
| Flat BVH | 63.45 | 456.44 | 41.19 | 114.69 |
| Compressed BVH4 (1 triangle) | 49.33 | 623.00 | 36.67 | 156.63 |
| Shared BLAS/TLAS | 61.51 | 471.00 | 39.51 | 118.56 |
| Compressed Wide BLAS/TLAS | 53.27 | 196.88 | 36.86 | 49.88 |

The compressed shared mode still needs a persistent compressed BLAS cache for
transform edits. These runs verify steady-state rendering; the first frame of
the default path also included initial shader compilation.

Evidence: `engine/build/checks/bvh-cleanup/summary.csv`, `check.log`,
`build.log`, `deploy-check.log`, and per-scene logs and final captures. All fourteen default and legacy configuration cases passed in settings-check.log.

### 2026-12-19 РІР‚вЂќ Shared BVH correctness and scene invalidation

Traversal handles parallel slabs explicitly and preserves nonzero ray
directions. Alternate roots use projected AABB endpoints with an error bound
computed before translation. The shared scene builder checks the packed
address budget and instance limit before recording BLAS work. Planning,
resource allocation and command recording are separate steps.

The [GPU regression test](../../engine/tests/render/radeonwidebvhcheck.cpp)
covers both intersection failures, the address limits, isolated binary
arenas and transitions through empty, transparent and degenerate geometry.
Closest-hit and any-hit comparisons passed with GPU-based validation on an
RTX 3070 Ti Laptop GPU. D3D12 reported zero errors and warnings.

Software GI and sky visibility now use a revision for traceable geometry.
In five seconds after the first validated hierarchy, moving a blended box
next to two opaque boxes caused zero additional builds, down from 262.
The static control also had zero rebuilds. Moving an opaque box still
invalidated the hierarchy. A persistent compressed BLAS cache for opaque
transform edits remains separate work.

Showcase Deploy now stages the optional Radeon Rays runtime, kernels and
licenses when available. The packaged motion_vectors scene loaded the DLL
and recorded GPU scene builds. The Debug and Release solutions for the
engine, Showcase and Terrain and the Showcase Deploy solution built without
warnings or errors. Local verification logs are summarized in
`engine/build/checks/bvh-review-fixes/verification.txt`.

### Reusing compressed BLAS across transform edits (2026-12-19)

Compressed Wide BLAS/TLAS now retains local instance order, filtered index
lists and a 48-byte GPU record per unique BLAS with its root and bounds.
The TLAS builder reads the current node offsets from the instance table
after compaction. A transform edit updates that table, the inverse and
forward transforms, hit remapping and the alternate-root TLAS on the direct
queue. The binary BLAS build arena remains transient.

The first move of a static mesh can change the spatial partition and
requires a full build. Reuse requires an unchanged partition, instance
order, buffer IDs, filtered local indices, LOD and cluster budget. A new
scene revision still refreshes the shading data and invalidates history.
The CPU still walks the triangle data to filter degenerates, recompute
world-space positions and refresh surfaces.

Release x64, RTX 3070 Ti Laptop, 1920x1080, 0 EV, LOD0, one diffuse ray
per pixel and full-resolution software reflections. The headless Showcase
fixture used the scene camera and moved node 125 in Sponza and node 253 in
Village by 1 cm per step along X. The table reports medians for steps 2-7
of the repeat run. The first run overlapped another Showcase process.
Wall time includes the synchronous render and GPU wait. Direct time covers
all direct-queue GPU work for that frame, including the update.

| Scene | Reused BLAS | Warm wall (ms) | Direct GPU (ms) | BVH during motion (MiB) |
| --- | ---: | ---: | ---: | ---: |
| Intel Sponza | 0 to 39/39 | 1085.27 to 396.34 | 176.01 to 90.52 | 271.38 to 197.13 |
| Village Street | 0 to 4/4 | 285.62 to 161.60 | 75.49 to 51.92 | 68.50 to 49.94 |

The first Sponza edit still took 1509.53 ms including the wait. BVH memory
is the reported allocation for the current hierarchy on step 4, excluding
transient scratch and retired resources. After compaction in a stationary
scene the retained bounds cost one additional 64 KiB allocation in each
test scene.

Final RGB mean absolute difference in 8-bit units over steps 4, 7, four
stationary frames later and the return to the original position was 0.012
in Sponza and 0.085 in Village. Repeating the same binary gave 0.013-0.016
and 0.078-0.088 respectively. The GPU regression also checks known hits
before and after moving a mirrored instance, and full rebuilds on changes
to local indices or the static partition.

Local evidence in `engine/build/checks/bvh-transform-cache/` includes
`compare_runs.txt`, `repeat/`, the build logs and `test/run.log`.

### Incremental ray tracing surfaces (2026-12-19)

The default Compressed Wide BLAS/TLAS path tracks the renderer's mesh
snapshot separately from the geometry revision. Within the same snapshot,
transform updates compare draw identities and matrices to the last traced
frame. The CPU updates scene bounds from per-draw boxes and submits instance
transforms to the TLAS builder. A compute dispatch for each changed local
draw reads its existing vertex buffer and filtered triangle table. It updates
the corresponding world positions and signed normal cofactors in place.
UVs, colors, primitive order and texture bindings stay unchanged.

The initial build and first promotion of a static mesh to a local BLAS
still process the full scene. Layout, winding and LOD changes and callers
without a stable snapshot use the existing validation path. Changing the
transform of an existing local instance needs no CPU triangle walk.

The Release 1080p fixture used the same node, camera and step sequence
as the compressed BLAS test. The baseline was the previous version with
BLAS reuse already enabled. All 39 BLASes in Sponza and all four in
Village were retained on edits 2-7. The GPU refreshed 27 draw ranges
in Sponza and one in Village. The first edit still promoted static meshes.

| Scene | Wall incl. wait (ms) | Direct GPU (ms) | BVH (MiB) |
| --- | ---: | ---: | ---: |
| Intel Sponza | 420.11 to 180.32 | 90.59 to 175.48 | 197.13 |
| Village Street | 175.01 to 55.63 | 52.48 to 52.29 | 49.94 |

These initial medians include six repeated edits. Another GPU workload
started between the baseline and candidate runs. Sponza direct time ranged
from 158 to 351 ms in the candidate. These are observed frame times only.
The run does not isolate CPU cost or establish a GPU speedup or regression.

Final RGB mean absolute differences (8-bit, captures 4/7/8/9) were 0.0145
for Sponza and 0.0904 for Village. Repeating the baseline gave 0.0128 and
0.0786. The D3D12 GPU validation fixture found no errors or warnings.
It checked static data preservation, nonuniform mirrored transforms, world
positions, normal cofactors, buffer identity and late GI activation.
Local evidence is in `engine/build/checks/bvh-surface-cache/`.

#### Isolated transform update timings (2026-12-19)

Release x64 on RTX 3070 Ti Laptop, 1920 x 1080, LOD0. Periodic checks
found no competing GPU clients or concurrent builds. A repeat with the
original binaries gave median wall times of 382.72 to 72.17 ms on Sponza
and 163.29 to 49.06 ms on Village for edits 2-7. Final RGB MAE on frames
4/7/8/9 was 0.0133 and 0.0834 respectively, within repeat-run variation.

For separate zone timings, a single test binary ran the incremental path
first and then forced the full CPU preparation path with BLAS reuse.
After six static frames and seven warm-up edits, four more cycles of
seven X translations gave 28 samples per scene and path. Medians below
are in ms except the new surface compute scope, shown in microseconds.

| Scene | CPU prepare to update | GPU surfaces (us) | GPU TLAS | GPU Direct | Wall incl. wait |
| --- | ---: | ---: | ---: | ---: | ---: |
| Intel Sponza | 278.524 to 0.803 | 6.144 | 3.880 to 4.406 | 89.50 to 70.13 | 370.11 to 72.72 |
| Village Street | 107.272 to 0.732 | 4.880 | 0.750 to 0.804 | 51.40 to 45.77 | 160.49 to 48.18 |

CPU scopes include command recording. GPU timestamps cover surface
updates including transitions separately from alternate-root TLAS build.
The first static promotion still took 1801 and 731 ms wall time in the
candidate. The first incremental update took 54.58 and 17.56 ms on CPU.
Local results are in `results/isolated/summary.txt` and
`results/warm35/zones.txt` under the fixture directory.

### Moving point light and pixel history (2026-12-19)

Exact equality of the previous and current light constants restarted NRD
on every position edit in both software diffuse and specular. The pixel
traces now keep history for position-only steps up to a quarter of the
point light radius. Larger jumps and other light edits still restart.
The hit lighting cache and probe update continue to compare all fields.

During motion REBLUR and RELAX use six accumulated frames and three
fast frames. REBLUR limits stabilization to two frames. The bilateral
fallback uses an eight-sample cap or the current batch if larger.
The normal limits return once the light stops.

Release x64, Intel Sponza, fixed camera, 1080p, 0 EV, Full/Full, REBLUR,
one shadowed light with radius 5 m and intensity 25. After warm-up the
light moved 24 times in 0.1 m steps from (-5, 1.5, -1.8) along +Z.
Direct Only luma was identical between builds. On the 58.3% of pixels
whose Direct Only luma never changed, mean absolute consecutive luma
deltas in 8-bit levels were:

| View | Before | After |
| --- | ---: | ---: |
| Final | 1.823 | 0.232 |
| Indirect Only | 1.820 | 0.193 |
| Indirect Specular Contribution | 2.605 | 0.276 |

This measures temporal variation, including real indirect light changes.
Keeping full history reduced Final variation further to 0.031, but five
frames after stopping, Final MAE against the same run 29 frames after
stopping was 0.62 versus 0.43 with short history and 0.60 before.
A final jump to Z = -10 produced 0.017 Final MAE between builds.
Runtime checks covered REBLUR only. Local evidence is in
`engine/build/checks/bvh-surface-cache/results/lightresponsive_stats.txt`.

#### Diffuse denoiser comparison on the same light path (2026-12-19)

Repeated the path above in separate Release processes. GPU markers
confirmed each diffuse filter on all 24 moving frames. Specular kept
REBLUR and sky irradiance kept RELAX throughout. Direct Only luma
matched across all runs. The final column uses the median GPU scope
for diffuse denoising or temporal accumulation before bilateral resolve.

| Filter | Final motion | GI motion | Final trail +5 | GI trail +5 | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| REBLUR | 0.232 | 0.198 | 0.664 | 1.541 | 2.11 |
| RELAX | 0.331 | 0.365 | 0.485 | 1.095 | 2.67 |
| Temporal Bilateral | 1.093 | 1.574 | 0.935 | 1.951 | 0.29 |

Motion uses the same fixed-direct metric as above. Trail is the signed
excess luma five frames after stopping versus a separate stationary
run at the final position (mean of frames 89-96). Each view uses the
same 180 most dimmed 24x24 tiles across all three filters, ranked by
the mean drop across filters. All luma values are in 8-bit levels.
REBLUR minimized flicker. RELAX responded faster to the moving light.
GPU temperatures varied across runs, so whole-frame speed differences
are inconclusive. No renderer settings changed. The local luma viewer,
analysis script and results are in
`engine/build/checks/bvh-surface-cache/results/denoisers/`.

#### Wide TLAS refit and half-resolution tracing (2026-12-19)

The shared compressed wide path stores the internal node count in the root.
After a transform-only change, one GPU thread visits the TLAS in reverse
allocation order. It updates local BLAS bounds, keeps world subtree bounds
and combines child bounds in place. It skips root expansion, SAH partitioning
and both temporary UAV allocations. Geometry or partition changes still
require a build. Large displacements may increase traversal cost over time.

Release, RTX 3070 Ti Laptop, fixed scene cameras, 1920x1080, 0 EV, LOD0,
one diffuse ray and one bounce, SSR with software fallback, REBLUR.
Measured 28 mesh-motion frames after 14 warm-up frames per case, with
1-7 cm X offsets repeated on node 125 in Sponza and 253 in Village.
The Sponza light case used 24 moving frames with static geometry.
Frame time includes a GPU idle wait per frame and excludes presentation.
Values are median milliseconds unless marked P95. The Half resolution
preset uses 960x540 for both ray buffers. Full remains the default.

| Scene and change | Trace | Root build to refit | Direct GPU before / after | Frame after | P95 after |
| --- | --- | ---: | ---: | ---: | ---: |
| Sponza mesh | Full | 4.433 / 0.148 | 72.235 / 69.594 | 72.444 | 75.556 |
| Sponza mesh | Half | 4.241 / 0.147 | 26.108 / 22.521 | 25.656 | 26.940 |
| Village mesh | Full | 0.832 / 0.031 | 46.873 / 47.000 | 49.331 | 50.581 |
| Village mesh | Half | 0.782 / 0.030 | 17.485 / 16.434 | 18.804 | 20.029 |
| Sponza light | Half | n/a | 24.601 / 24.977 | 27.090 | 28.760 |
| Sponza light | Half + Reuse Sun CSM | n/a | 23.267 / 22.790 | 24.462 | 25.251 |

One Half light frame took 31.134 ms. With CSM the maximum was 26.654 ms.
The light-only case never refits and illustrates run-to-run timing variation.
Final RGB8 MAE for Full before vs after was 0.015 on Sponza and 0.098 on
Village. Half repeat MAE was 0.016 and 0.112. Half vs Full after refit
was 1.982 and 2.433 respectively. These compare the last frame only.
The wide BVH regression suite passed GPU validation with zero errors
and warnings. Local data, frame comparison and script live under
`engine/build/checks/bvh-surface-cache/results/refit30/`.

#### Any Hit compaction and sun CSM default validation (2026-12-20)

Selected Any Hit compaction and Reuse Sun CSM in RenderPassSettings.
Explicit ray_compaction values off and disabled restore local-only Any Hit
packing. software_gi_sun_csm can still be disabled independently.

Release, RTX 3070 Ti Laptop, 1920x1080 Full for both ray buffers, LOD0,
one diffuse bounce, one ray, 0 EV, hybrid SSR and REBLUR. Each block starts
at the scene camera, warms for 14 frames, moves and rotates for 24, and
holds for 6. Direct queue median GPU ms excludes presentation and readback.
Each mode pools two blocks with reversed order. Both compaction modes
reuse sun CSM where a directional light exists. Baseline disables both.

| Scene | Baseline | Any Hit | All rays | Any Hit P95 |
| --- | ---: | ---: | ---: | ---: |
| Village Street | 40.554 | 38.537 | 39.201 | 39.780 |
| Cornell Box | 15.340 | 15.542 | 16.328 | 15.948 |
| Cornell Box Spheres | 19.019 | 19.327 | 20.056 | 19.610 |

Separate counter runs on Village resolved 223966 diffuse and 84408
specular sun visibility tests per frame via CSM. Neither Cornell scene
has a sun. Both pay a small compaction overhead on point shadow rays.
The preceding Sponza test measured 67.622 ms baseline, 56.955 ms for
Any Hit plus CSM and 57.076 ms for All plus CSM on a moving mesh.

For image validation, reload scene resources with each fresh renderer
and check the wide BVH. Discarded a trial that reused a consumed model
upload and fell back to unoccluded sky. All nine final runs built the
wide BVH with no logged warnings or errors. Compare 30 frames with the
same path after warm-up. Temporal error measures the absolute difference
between consecutive RGB8 frame deltas in the two runs.

| Scene | Any Hit MAE | Baseline repeat MAE | Temporal error | Repeat temporal error |
| --- | ---: | ---: | ---: | ---: |
| Village Street | 0.17588 | 0.18145 | 0.29856 | 0.30612 |
| Cornell Box | 0.02278 | 0.02312 | 0.04009 | 0.04143 |
| Cornell Box Spheres | 0.02888 | 0.03302 | 0.05000 | 0.05691 |

The errors are within the observed run-to-run variation on these paths.
Isolated differences remain. Local timings, matched frames, and the
comparison viewer are in engine/build/checks/bvh-surface-cache/results/
under compgate and compreset. The settings smoke test covered Showcase
and seven overrides.

### Ray tracing settings audit after GI cleanup

Release at 1920x1080, fixed scene cameras, 0 EV, full Software GI and
Software Specular with SSR fallback, one diffuse ray and one bounce,
High geometry, Compressed Wide BLAS/TLAS, Sun CSM reuse. The baseline
uses Any Hit compaction, no sorting, both lighting caches and no pairing.
Each row changes one setting. After 24 initial frames, reset motion
history for each case, warm up for 10 frames and record 14 frames.
Repeat in reverse order. Values are median Direct queue GPU work in ms
across 28 frames, excluding presentation and output readback.

| Change | Intel Sponza | Village Street |
| --- | ---: | ---: |
| Baseline | 53.25 | 39.06 |
| No compaction | 54.78 | 40.03 |
| Primary compaction only | 54.78 | 40.94 |
| All rays compacted | 53.42 | 39.68 |
| Direction sorting | 54.52 | 40.22 |
| Origin + Direction sorting | 51.38 | 39.63 |
| Pair primary rays | 52.96 | 38.82 |
| Reuse Shadow Visibility | 55.05 | 40.71 |
| Disable Sky Bounce Cache | 56.09 | 41.63 |
| Disable Hit Lighting Cache | 54.13 | 39.90 |
| Baseline repeat | 53.16 | 39.02 |

Remove primary-only and all-ray compaction and direction-only sorting.
All-ray compaction is close to a tie on Sponza and loses on Village.
Keep spatial sorting optional. It compacts its own primary rays and
requires valid scene bounds. Keep defaults unchanged. Legacy settings
for the retired modes fall through to the configured defaults.

Mean absolute luma differences for these variants stayed below 0.24
on an 8-bit scale. The repeated baseline itself differed by 0.157
and 0.102 respectively. These static samples cannot validate motion.
Pairing secondary rays needs a separate test with multiple bounces,
and shadow reuse needs a workload with active point lights.
Local run data lives under engine/build/checks/bvh-surface-cache/results/rtaudit.

### Reuse Shadow Visibility decision

Tested the many_lights scene with 96 point lights using the same Release
1080p configuration as the ray tracing audit. Alternated the order of
five off/on pairs. Each block had 10 warmup and 14 measured frames.
Ray counters ran in a separate pair to avoid timing their overhead.

| Reuse Shadow Visibility | Direct GPU median | P95 |
| --- | ---: | ---: |
| Off | 13.989 ms | 14.171 ms |
| On | 14.390 ms | 14.531 ms |

The cache lost in all five pairs. In the sampled cache-on frame,
all 65,527 active diffuse point shadow rays and all 7,825 active
specular point shadow rays were traced. No duplicate was eliminated.
Remove exact shadow-ray reuse and its three buffers (44 MiB of logical
capacity when allocated). Keep Any Hit compaction and Sun CSM reuse.
Traced now duplicates Valid, so the ray table only needs Valid.
Local results are under engine/build/checks/bvh-surface-cache/results/shadowab.

### GI and specular ray pairing audit

Release, RTX 3070 Ti Laptop, 1920x1080, 0 EV, fixed cameras, Software GI
and Software Specular at Full, SSR fallback, one diffuse ray per pixel,
Any Hit compaction, no sorting, Compressed Wide BLAS/TLAS. Four pairs
in alternating order per comparison. Each block warmed for 10 frames
and recorded 14 frames. Values are median Direct queue GPU work in ms
over 56 frames per setting. Compare off and on within each row only.

| Scene | Pairing switched | Off | On |
| --- | --- | ---: | ---: |
| Intel Sponza | Primary | 52.764 | 52.746 |
| Village Street | Primary | 40.118 | 39.736 |
| many_lights | Primary | 13.940 | 13.964 |
| Intel Sponza | Bounce | 77.679 | 82.485 |
| Village Street | Bounce | 53.516 | 55.012 |
| Intel Sponza | Shadow (sun) | 62.810 | 61.500 |
| Village Street | Shadow (sun) | 41.730 | 41.535 |
| many_lights | Shadow (point) | 13.440 | 13.352 |

Primary ran with the normal lighting caches. Secondary comparisons
kept Primary paired on both sides. Bounce used two diffuse bounces
with Sky Bounce Cache off. Shadow used one bounce with Hit Lighting
Cache off, and disabled Sun CSM reuse for the sun tests. GPU zones
confirmed paired primary generation and the respective secondary
traversals. The many_lights scene did not exercise sky bounces.

A second Village run gave 38.991 / 38.808 for Primary, 52.587 / 55.501
for Bounce and 41.721 / 41.738 for Shadow. Keep Primary and Shadow
optional. Remove Bounce. It lost every pair, and the combined
closest-hit dispatch forced the terminal specular segment to fetch
hit attributes when an any-hit visibility query suffices. Static
off/on mean absolute luma differences were below 0.17 on a 0-255 scale.
Local data is under engine/build/checks/bvh-surface-cache/results/
in pairab and pairrepeat.

### Four-mode BVH audit after ray pairing cleanup

Release x64, RTX 3070 Ti Laptop, 1920x1080, fixed default camera per
scene, 0 EV, High geometry (LOD0), Full Software GI and Software Specular,
SSR fallback, one diffuse ray and one bounce. Any Hit compaction, Sun CSM
reuse and both lighting caches enabled, pairing and sorting disabled.
Two runs with different mode orders and a reverse sweep in each run.
Each block discarded 24 frames and measured 36, for 144 frames per mode
per scene. Checked the active mode and stable allocations after each block.

| Scene | Mode | GPU ms | P95 ms | Traversal ms | BVH MiB | Build scratch MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| intel_sponza | Flat BVH | 60.98 | 62.19 | 37.05 | 456.44 | 85.81 |
| intel_sponza | Compressed BVH4 | 44.87 | 46.61 | 20.51 | 623.00 | 85.81 |
| intel_sponza | Shared BLAS/TLAS | 55.51 | 56.44 | 31.09 | 471.00 | 12.00 |
| intel_sponza | Compressed Wide BLAS/TLAS | 53.48 | 54.33 | 29.06 | 196.94 | 12.00 |
| village_street | Flat BVH | 39.08 | 40.78 | 19.91 | 114.69 | 21.62 |
| village_street | Compressed BVH4 | 34.57 | 35.23 | 15.35 | 156.62 | 21.62 |
| village_street | Shared BLAS/TLAS | 37.55 | 39.40 | 18.08 | 118.56 | 10.88 |
| village_street | Compressed Wide BLAS/TLAS | 39.19 | 41.07 | 19.95 | 49.94 | 10.88 |

GPU time is median Direct queue work without presentation, readback or
hierarchy build. Traversal is the median sum of six BVH traversal zones
per frame. BVH memory uses D3D12 allocation sizes for the active hierarchy,
alternate TLAS and remaps. Build scratch is separate and excludes other
temporary allocations. These figures exclude scene materials, shading
attributes, ray buffers and traversal scratch. They do not measure peak VRAM.

Compressed BVH4 keeps the flat hierarchy (456.44 / 114.69 MiB) plus
compressed data (166.56 / 41.94 MiB). Investigate whether the binary
source can be released after conversion while preserving failure handling.
Keep compressed wide BLAS/TLAS as the low-memory default with transform
updates. Keep Flat as the SDK fallback and reference. The binary shared
mode is the first removal candidate. It beats shared wide on Village
but loses to BVH4 on both static scenes and costs more memory than
shared wide. Check repeated instances and moving objects before deleting
its dedicated path. Do not remove shared TLAS infrastructure.

Raw timings and luma captures are in engine/build/checks/bvh-surface-cache/
results/bvhaudit4 and results/bvhverify4. Only static views were tested.

### Retire the binary BVH after BVH4 conversion

Use the four-mode audit settings and mode orders above, 144 recorded
frames per scene and mode. Compare bvhaudit4 and bvhverify4 against
wideclean. Discard the initial widesingle run because the unmodified
flat control drifted from 64 to 368 ms on Sponza. The final Village run
also slowed in the last block across all modes. Small timing differences
cannot be attributed entirely to traversal changes.

| Scene | GPU ms before / after | P95 ms | Traversal ms | Resident BVH allocation MiB |
| --- | ---: | ---: | ---: | ---: |
| Intel Sponza | 44.87 / 45.22 | 46.61 / 46.58 | 20.51 / 20.90 | 623.00 / 309.25 |
| Village Street | 34.57 / 35.09 | 35.23 / 38.97 | 15.35 / 15.79 | 156.625 / 77.8125 |

The input tree is temporary after successful conversion. Singleton leaves
previously read the input directly and now require 40 bytes per triangle.
Peak build memory can increase while both representations coexist.
The compressed traversal skips culling for unrepresentable bounds and
scans packed triangles on stack overflow. The latter is a slow safety path.
The Release wide BVH check released each source before traversal and passed
with zero D3D12 validation errors and warnings for budgets 1, 2, 4 and 8.
Mean absolute 8-bit luma deltas against the four corresponding static
frames stayed below 0.012 on Sponza and 0.031 on Village.

### Four-mode BVH motion audit

Release, RTX 3070 Ti Laptop, 1920x1080, fixed camera, 0 EV, LOD0.
Each scene and mode started in a separate process with eight static frames.
Move node 125 (master_material, 27 instances) in Intel Sponza or node 253
(terre_0, one instance) in Village Street by +1 through +7 cm on local X
relative to the original position, repeating five times. Verify mode and
revision after each edit. Synchronize between frames. First edit is a
single observation. Median and P95 cover edits 8 through 35.

CPU includes scene preparation and transform recording. GPU includes the
scene BVH build or compressed wide TLAS update with surface updates.
Count only parent zones, excluding ray traversal and frame synchronization.
Times are in ms. Memory is steady BVH allocation, excluding build scratch.

| Scene | Mode | First CPU | First GPU | Median CPU | Median GPU | P95 CPU | P95 GPU | MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| intel_sponza | Flat BVH | 353.14 | 53.00 | 348.234 | 52.945 | 407.922 | 56.205 | 456.44 |
| intel_sponza | Compressed BVH4 | 371.61 | 54.94 | 389.385 | 55.088 | 431.966 | 59.029 | 309.25 |
| intel_sponza | Shared BLAS/TLAS | 1651.29 | 86.29 | 327.189 | 26.000 | 380.641 | 28.371 | 471.00 |
| intel_sponza | Compressed Wide BLAS/TLAS | 2081.16 | 213.61 | 0.137 | 0.167 | 0.232 | 0.170 | 197.12 |
| village_street | Flat BVH | 119.26 | 17.12 | 126.287 | 17.994 | 176.883 | 18.667 | 114.69 |
| village_street | Compressed BVH4 | 142.36 | 17.63 | 144.507 | 19.636 | 170.942 | 21.155 | 77.81 |
| village_street | Shared BLAS/TLAS | 579.56 | 23.43 | 132.240 | 9.037 | 161.271 | 9.246 | 118.56 |
| village_street | Compressed Wide BLAS/TLAS | 851.32 | 29.45 | 0.085 | 0.042 | 0.206 | 0.044 | 49.94 |

Compressed wide promoted previously static geometry on the first edit.
Static partitioning alone took 669.90 / 99.50 ms on CPU. The second CPU
update still took 137.68 / 55.74 ms, dropping below 0.2 ms on edit three.
Subsequent refits reused all 39 / 4 BLAS. Binary shared reused BLAS but
still ran scene preparation. Against Flat, mean absolute 8-bit luma error
on edits 29 and 35 stayed below 0.016 / 0.105 for all modes.

Keep compressed wide for movement, BVH4 for static scenes and Flat for
fallback and validation. Retire the dedicated binary shared traversal
after checking repeated instances. Preserve the shared infrastructure.
Consider separating known movable instances at initial build to avoid
the first-edit partition cost. This test covers rigid translations only.

### Mobility and first transform update

Repeat the motion audit above for Compressed Wide BLAS/TLAS with temporary
level copies marking only node 125 (Sponza) or 253 (Village) as Movable.
Keep the parent actor Static. Check that cloning preserves the node flag
and that marking the parent Movable covers an unmarked node. All 35 edits
per scene refit the TLAS. The first edit reused 39 / 4 BLAS respectively.

| Scene | First CPU ms, original / Movable / prewarmed Movable | First GPU ms, original / prewarmed | Median CPU / GPU ms, edits 8-35 | First frame wall ms, original / prewarmed |
| --- | ---: | ---: | ---: | ---: |
| Intel Sponza | 2081.16 / 74.09 / 0.214 | 213.615 / 0.164 | 0.114 / 0.163 | 2401.62 / 58.34 |
| Village Street | 851.32 / 39.82 / 0.154 | 29.447 / 0.042 | 0.080 / 0.041 | 923.57 / 44.18 |

The original values come from the preceding audit. Each first edit is one
observation. Preparing the refit and surface update pipelines during shared
scene construction shifts their creation cost to loading. The measurement
does not include loading or changing mobility at runtime. Against the original
compressed wide output, mean absolute 8-bit luma differences on edits 29 and
35 were below 0.017 on Sponza and 0.104 on Village.

### Experimental settings cleanup after Mobility

Reviewed the 75 original RenderPassSettings fields against renderer references,
the settings loader and Debug Menu. The decisions below use earlier measurements
in this document. They are not new timing results.

| Control or variant | Decision | Evidence or constraint |
| --- | --- | --- |
| Prune Deferred Nodes | Remove from BVH4, settings, UI and tests | The eight-entry variant increased Direct work from 52.17 to 52.67 ms on Sponza and 39.55 to 41.64 ms on Village. Two extra PSOs were requested even when disabled. |
| Octant traversal | Remove disabled shader branch | Packed axes reduced register use but slowed live traversal by 1.4% on Sponza. Keep nearest-child ordering. |
| Adaptive SAH leaves | Remove disabled shader branch | Fixed leaves used 903,644 internal records versus 1,040,937 with adaptive leaves. Reserved memory was identical. No repeatable speedup. |
| Shared build flags | Consolidate | All shared builds use one treelet pass, SAH planning, contiguous children and depth-first layout. Preserve runtime capacity and incomplete-plan fallbacks. |
| Primary and shadow pairing | Keep optional, off by default | Primary improved Village in both runs. Shadow improved some sun tests and was neutral on repeat in Village. Only bounce pairing was retired. |
| Origin + Direction sorting | Keep optional | Sponza benefited, Village regressed. |
| Confirmed screen hits | Keep optional | Reduced secondary ray count in the single-bounce hybrid path. |
| Sky merge, sky cache and hit lighting cache | Keep | Separate sky sampling has a different sample budget. Caches saved GPU time in the settings audit. |
| Fixed 1080p, adaptive blocks, denoisers and screen trace methods | Keep | They expose different resolution, reconstruction and quality policies. Fixed 1080p differs from Full on smaller viewports. |

The removed JSON key ray_tracing_prune_pending is ignored. Existing default
traversal and lighting choices are unchanged. No third-party changes.
