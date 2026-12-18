# 040 — Cornell Box indirect lighting comparison

- Date 2026-12-07
- Status in progress
- Related work [Technology roadmap](../TechnologyRoadmap.md)
- Authorization user request to try the GI methods reviewed for Boreal

## Outcome and scope

Use `cornell_box_spheres` to compare baked, mixed, screen-space, light-space, world-space, and hardware ray-traced diffuse GI. External renderer experiments establish references. Boreal prototypes use the same test scene and share the comparison procedure.

## Comparison procedure

- Record the scene revision, renderer, adapter, camera, exposure, render resolution, light settings, and active GI method with each capture.
- Use the preset camera at 60° vertical FOV, 1920 × 1080, 0 EV, a black environment, and the ceiling point source. Keep light settings, point-shadow behavior, materials, and postprocessing fixed within each pair.
- Save linear HDR with GI disabled and enabled. Compare the difference on the matte sphere, the floor, and both colored wall regions. Retain display previews for inspection.
- Rotate the camera to put a contributing wall outside the frame. Insert an occluder between a lit wall and the sphere. Record what each method does in both tests.
- Measure the entire GI path in Release, including setup or updates, tracing, filtering, and compositing. Report elapsed time and memory on the tested adapter. Offline render and bake durations have their own measurements.

## Experiments

| Experiment | Scope | Status |
|---|---|---|
| Direct control and Cycles references | Direct-only, one diffuse bounce, and multiple bounces with optional glossy reflections | Boreal direct and normal captures verified. Cycles one-bounce EXRs verified and multi-bounce reference rendered. |
| Baked GI | Runtime sampling of diffuse irradiance probes and a separate UV lightmap comparison. Test CPU and hardware-assisted baking where available. | EEVEE 7 × 7 × 7 baked probe volume verified. UV lightmaps pending. |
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
32-byte ray and a 4-byte instance-only result. A dense 1920 × 1080 Gather with 16 rays per pixel would need about 9.02 GiB per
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

Release validation on RTX 3070 Ti Laptop GPU used 1920 × 1080, one diffuse ray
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
| Intel Sponza | Flat BVH | 42.59 | 65.47 | — | — |
| Intel Sponza | BVH4 | 32.78 | 55.38 | 0.017 | 242 MiB |
| Intel Sponza | BVH8 | 41.73 | 64.43 | 0.013 | 242 MiB |
| Village Street | Flat BVH | 23.10 | 40.62 | — | — |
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
| Intel Sponza | BVH4 | 32.91 | 55.51 | 254,241,460 | — |
| Intel Sponza | Compressed BVH4 | 30.13 | 52.67 | 174,479,412 | 0.016 |
| Village Street | BVH4 | 21.97 | 39.47 | 63,884,708 | — |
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

### Cornell Box software GI prototype

Software GI is opt-in through the Showcase SSGI settings. It uses a Radeon Rays world-space BLAS and 216 probes with 96 rays per
probe by default. Closest-hit queries gather surfaces. Any-hit queries check visibility to the first active point light. A compute pass
stores directional irradiance and distance moments, and a fullscreen pass resolves the probes at the G-buffer surfaces.
Camera motion leaves the probe cache intact. Changes to opaque geometry rebuild the BLAS and primary hits. Changes to the
selected light update the shadow rays and probe lighting.

Release A/B captures used a 1920 × 1080 target, 0 EV, 100% shadow strength, a 0.65 m side step, and a 27° turn with SSR disabled.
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

The comparison uses a fixed camera and ceiling light at 1920 × 1080 and 0 EV. Local luminance variation measures the RMS of
the linear back-wall crop after subtracting a 77 × 77 local box average and discarding the crop border. Rejected probe markers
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
A depth- and normal-weighted 3 × 3 filter also upsamples the result. Geometry changes, light changes, and mode switches invalidate
history. The trace size is capped at 960 × 540.

The comparison keeps the 1920 × 1080 Cornell Box camera, one ceiling light, 100% shadow strength and 0 EV fixed, with SSR disabled.
The pixel result develops a localized red and green contact shadow under the matte sphere. It resolves the wall junctions with
fewer broad probe-grid lighting variations. Fine noise remains visible in the accumulated result. Captures and timing data are
under `engine/build/checks/software-gi-pixel-ab/`.

In a separate Release timing run on the RTX 3070 Ti Laptop GPU, pixel GI took 1.16 ms median (1.83 ms P95) and cached 192-ray
probe GI took 1.17 ms median (2.06 ms P95). These are the GI passes in Indirect Only with a stable camera and light. Pixel GI
includes both ray queries, temporal accumulation, and the full-resolution bilateral resolve. BVH construction is outside the
measured frames. The selected 85 × 23 floor patch under the matte sphere averaged 0.0079 linear luminance with pixel GI and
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

- Boreal revision `6f6d5c4`, Release engine library, fixed-camera capture harness. RenderDoc replay confirmed a 1920 × 1080 `SceneLightingHDR` target, zero diffuse IBL, and the preset camera. The local EXR and capture are under `samples/borealshowcase/build/checks/cornell-gi-baseline/`.
- Blender 5.3 used the existing reference scene and camera. EEVEE used 128 render samples and a 7 × 7 × 7 diffuse probe volume with 512 bake samples. The screen-space test used EEVEE Fast GI without the probe volume. The OptiX Cycles reference used 512 spp with caps of eight total, six diffuse, and four glossy bounces. The local 1920 × 1080 EXRs, preview sheet, run scripts, and metadata are under `samples/borealshowcase/build/checks/cornell-gi-comparison/`.
- On a fixed 11 × 11 patch near the bottom of the matte sphere at pixel `(766, 875)` from the top left, linear luminance was 0.000 in EEVEE Direct, 0.028 with screen-space GI, and 0.263 with baked probes. The Cycles one-diffuse-bounce reference was 0.126 and the multi-bounce reference was 0.308. These values characterize the tested pixels and settings.
- Moving the EEVEE point light by 0.70 m without updating the probes changed direct illumination on the right side of the matte sphere. At `(873, 820)` the direct term increased from 0.049 to 0.169. The additional baked contribution remained approximately 0.438 at both positions.
- The updated Boreal direct baseline with point shadows is under `engine/build/checks/point-shadow-bias/`. At 1920 × 1080, RenderDoc verified all six slices of the 512 × 512 cube and matching camera settings across four captures. Linear floor luminance at `(894, 966)` drops from 0.318 to 0 with shadows. A 0.70 m light shift moves the shadow footprint.

## Verification limits

Boreal applies a finite-radius window to point-light attenuation. The current Cycles reference uses an inverse-square point light and casts shadows from it. The Boreal baseline at `6f6d5c4` predates point-light shadows. Use the updated shadowed baseline for the first GI comparison. Use the GI-enabled minus GI-disabled difference within each renderer before comparing absolute HDR values across renderers.

The test adapter is an RTX 3070 Ti Laptop GPU. Showcase still targets 1080p at 60 FPS on its baseline hardware. A visual reference run does not establish a real-time budget.

## Continuation

The raster SSGI pass reads opaque HDR lighting and the G-buffer after Deferred Lighting.
It traces cosine-weighted directions, filters the incoming HDR with a 5 × 5 kernel weighted by
surface depth and normal, then applies the receiver's diffuse reflectance. SSGI is enabled by default.
Use **Render > Passes > Screen-space global illumination > Enabled** to toggle the pass and
**Render > Debug view > Indirect Only** to inspect its output.
Use **Noise pattern** in the pass settings to compare **IGN** (the default) with **2D Blue Noise**.
Both settings rotate the ray pattern once per pixel. The 64 × 64 blue-noise mask is static.
**Ray count** selects 4, 8, 16, or 32 directions. The default is 8.
**Max Trace Distance** controls the ray length with a fixed 0.10 m spacing between probes. The default is 1 m.

The 960 × 540 Release comparison in Cornell Box Spheres verified exact additive HDR composition
after RGBA16F rounding. The shadowed matte sphere received a mean indirect luminance of 0.0343.
The diffuse contribution was zero on all 27,188 classified metallic sphere pixels.
D3D12 GPU validation passed toggles and resize without warnings.

In the matched 16-ray comparison at 960 × 540, filtering reduced the local luminance RMS residual
across the shadowed matte sphere by 92.5%. Its mean indirect luminance remained about 0.03436.
All 27,188 classified metallic sphere pixels retained zero diffuse contribution.

At 1920 × 1080 and 0 EV, the red bounce remained visible during the 0.60 m lateral pass. During the fixed-position yaw,
it faded on the tracked matte sphere as the usable red wall samples left the screen. The entire wall was off-screen at the end of the 28° yaw.

### SSGI noise pattern comparison

Both modes used the same 48 camera poses on the lateral pass in Release at 1920 × 1080, 0 EV, and 16 rays. TAA and FXAA were disabled.
The IGN PNGs matched the preceding lateral pass byte-for-byte. RenderDoc confirmed identical inputs to both trace draws at frame 24.
On the same matte-sphere patch, Blue Noise decreased the raw HDR local luminance residual RMS by 3.5% and increased it by 21.4%
after spatial filtering. The residual is luminance minus the mean of its four immediate neighbors. This measurement covers one patch
in one frame. Across the pass, tracking 285 points on the matte sphere in the output PNGs gave 7.9% smaller average per-point
frame-to-frame luminance changes and 19.8% higher spatial residual RMS with Blue Noise. The frame-to-frame change of the patch mean
increased by 12.5%. The PNG analysis reconstructs approximate linear luminance and includes quantization and interpolation effects.
A live IGN → 2D Blue Noise → IGN settings change on the same renderer matched the corresponding reference PNG at each step.
Captures, poses, and comparison reports are under `engine/build/checks/ssgi-noise-ab/`.

The 1920 × 1080 ray-count check used the midpoint from that same camera pass at 0 EV. All four presets were checked with both noise
patterns. The 16-ray PNGs matched their archived reference files byte-for-byte, including after switching back from another count.
Run logs are under `engine/build/checks/ssgi-ray-count-runtime/`.

The default was set to 8 rays with IGN after measuring both noise patterns at all four ray counts. In Cornell Box Spheres at 1920 × 1080,
the live GPU median for trace plus filter was 5.27 ms at 8 rays and 9.78 ms at 16 rays. Normalized luminance RMSE relative to a 128-ray
screen-space reference was 13.81% and 9.23% on the matched camera pass. The quality reference and timing matrix are under
`engine/build/checks/ssgi-quality-bench/` and `engine/build/checks/screen-space-defaults/results/`.

### SSGI trace distance comparison

At 1920 × 1080, 0 EV, 8 rays, and IGN, the 1, 2, and 3 m presets used up to 10, 20, and 30 probes per ray.
In a 5 × 5 patch of floor shadow centered at `(850, 975)`, filtered linear indirect luminance was
0.00000465, 0.01320, and 0.03963 respectively. The matching Cycles EXR gave 0.08069 for one diffuse
bounce and zero direct lighting. The 1 m raw and filtered targets matched the previous capture byte-for-byte.
The capture data are under `engine/build/checks/ssgi-trace-distance/`.

### Wall bounce with full point shadows

RenderDoc confirmed 100% point shadow strength and zero direct light in the 5 × 5 floor patch at `(850, 975)`.
At 1920 × 1080 and 0 EV, the 8-ray, 1 m preset contributed 0.000005 linear luminance there.
The 32-ray, 3 m preset raised it to 0.04185. The lower red and green sides of the matte sphere reached 0.02319 and 0.04022.
The matching Cycles diffuse increments were 0.08069, 0.12217, and 0.14104, measured as one-bounce minus direct-only HDR.

Scene copies with each wall's diffuse color set to black separately kept the same camera, depth and normal buffers. At 32 rays and 3 m,
the red and green walls contributed 0.00132 and 0.01891 linear luminance to the floor patch. The red wall contributed 0.00206 on the red
side of the matte sphere, and the green wall contributed 0.00655 on the green side. The nearby floor patch at `(825, 963)` reached 0.35004
against 0.03051 in Cycles. Turning off the panel emission reduced that patch to 0.34299. Rejecting fully metallic hits gave 0.35004.
Keep the existing SSGI defaults for subsequent tests. Captures and HDR measurements are under `engine/build/checks/cornell-wall-bounce/`.

### SSGI flash during a lateral camera pass

A 48-frame, 0.60 m lateral pass at 1920 × 1080 used 0 EV, full point shadows, 8 IGN rays, a 3 m trace range, and a 0.10 m step. SSR,
TAA, and FXAA were disabled. The floor point near `(-0.610, 0, -0.005)` had zero opaque lighting in frames 28–30. Linear luminance
in Raw was 0.03956, 0.49964, and 0.00488. Indirect Only and Final both measured 0.11571, 0.49062, and 0.10318.

Ray 0 from neighboring floor pixel `(715, 983)` in frame 29 contributed about 57% of the spatial filter's weighted incoming luminance.
The screen-space trace read the ceiling light panel at `(959, 27)`, 2.727 m away, with incoming luminance 51.59. A triangle intersection
against the scene GLB hit the matte sphere first, 0.100 m from the ray origin. The GPU depth delta was −0.023346 m at the origin and
+0.000061 m at the first marched probe, already on the sphere. Starting with `previous_in_front = false` lost that first crossing.
The trace accepted the later crossing at the ceiling panel. Captures and per-ray measurements are under
`engine/build/checks/cornell-ssgi-flash/`.

In a diagnostic shader copy, seeding the first interval with the origin probe made the same ray hit the matte sphere at `(724, 945)`.
The filtered floor luminance fell from 0.49062 to 0.01086 with identical opaque lighting inputs. This checks the cause for the selected flash.

The SSGI trace now samples the origin once per receiver pixel and shares its result across all rays. A repeat of the full 48-frame pass
matched all 187,680 tracked projection rows. RenderDoc confirmed identical opaque HDR inputs for frames 28–30. Their Final floor luminance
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

RenderDoc verified all four combinations of SSGI and SSR at 1920 × 992 with 1 EV, 8 IGN rays, and a 1 m trace range. Green in the final HDR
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

At 1920 × 992 and 1 EV, RenderDoc measured 0.00571 versus 0.00151 RMS high-frequency HDR luminance on the static green panel in
test_pbr_material. Both variants used eight IGN rays and the same 1 m trace distance. Mean luminance was 0.02754 versus 0.02762.
The first temporal frame matched the spatial result bit for bit, including after reenabling SSGI and explicitly invalidating history.

The 48-frame Cornell Box lateral pass used 1920 × 1080, 0 EV, eight IGN rays and a 3 m trace distance. The projections matched across both runs.
On the shadowed floor, mean successive-frame luminance variation dropped from 0.03772 to 0.00367 while mean luminance changed from
0.10297 to 0.10205. Those values estimate HDR luminance from the tone-mapped Indirect Only output.
Captures and measurements are under engine/build/checks/ssgi-temporal/.

### Point-shadow brightness after temporal filtering

The fixed camera at 1920 × 1080 and 0 EV used 8 IGN rays and 24 warm-up frames per trace range. RenderDoc measured the center of the floor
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
It writes diffuse reflectance and normals alongside the original six 512 × 512 depth faces, samples 256 equal-solid-angle directions,
and gathers one diffuse bounce. When a capture is available, this mode replaces SSGI in Final and Indirect Only. It is disabled by default.

At 1920 × 1080, 0 EV and 100% shadow strength, RenderDoc verified that all six depth slices matched the depth-only capture byte for byte.
The 221 contributing samples also matched after moving the camera 0.30 m. At the original pose, linear luminance in the 5 × 5 floor patch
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

The fixed 1920 × 1080 comparison used 0 EV, 100% shadow strength and 256 RSM directions. RenderDoc confirmed byte-identical direct shadow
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

A matched 1920 × 1080 Release capture at 0 EV and 100% shadow strength used the same direct HDR lighting, camera, shadow cubemap and
VPL data. The median of five RenderDoc GPU replays was 309.705 ms for full RSM and 6.504 ms for fast RSM. The fast timings were 0.009 ms
for sample preparation, 6.281 ms for the 960 × 540 gather and temporal accumulation, and 0.217 ms for full-size resolve.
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
reprojection checks the actual lookup bounds and weights taps by depth and normal agreement. The resolve blends a 3 × 3 neighborhood
using depth and normal weights to suppress noise on compatible surfaces.

A matched 1080p camera sweep used 960 × 540 gather, eight samples, 0 EV, 100% point shadows, and SSR disabled. The high-frequency
luminance error relative to the fixed-VPL reference fell from 0.00414 to 0.00248 during movement after 96 warm-up frames. The overall
moving luminance RMSE changed from 0.00655 to 0.00671. The stationary comparison showed softer bands under the sphere. Captures and
metrics are under `engine/build/checks/rsm-motion-stability/`.

### Sphere shadow terminator

The matte sphere had smooth G-buffer normals and a faceted lighting transition in full RSM with BVH visibility. The same transition was
smooth with RSM visibility disabled. A temporary 48 × 24 mesh reduced the visible facets in the matched 1080p captures. The tracked
scene uses the original 24 × 12 mesh with 528 triangles per sphere for the renderer-side comparison. The matched captures are under
`engine/build/checks/rsm-sphere-facets/`.

The G-buffer stores a smooth-surface offset derived from interpolated vertex tangent planes alongside the geometric normal. RSM uses a
bounded fraction of the offset to start grazing visibility rays above the rasterized face. The reconstructed receiver and the emitter
endpoint remain the inputs to the lighting calculation. This adds four bytes per pixel to the geometry target.

On the original asset, the matched full-RSM capture reduced high-frequency display-luma RMS from 0.2296 to 0.0424 on the matte sphere.
G-buffer normals, Direct Only, and Indirect Only with BVH visibility disabled matched byte for byte. The 365 × 75 floor contact crop
also matched byte for byte in full RSM and in both Final captures. The comparison is under `engine/build/checks/rsm-sphere-facets/engine-tangent-origin/`.

### RSM emitter footprint visibility

RSM sample preparation now captures four nearby endpoints per virtual light. It rejects taps across depth and normal discontinuities
and falls back to the center for invalid taps. The center still provides the flux and form factor. Fast Gather estimates visibility
with one query per selected emitter and accumulates different taps over time. Full-resolution reference traces two opposing taps
per emitter to estimate partial visibility.

At 1080p, 0 EV and 100% point shadow strength, the full-reference floor crop's high-frequency display-luma RMS fell from 0.6975 to
0.5222. Four taps yielded 0.4028 but increased the median GPU replay draw time from 317.75 ms to 1165.98 ms, compared with 613.96 ms
for two taps. Fast Gather at 960 × 540 and eight samples showed a subtler change, with more fine grain in the static crop. Its RSM
draws took 6.59 ms versus 6.18 ms. The measurements use five RenderDoc replays per capture. Captures and matched stills are in
`engine/build/checks/rsm-soft-visibility/`.

### Point RSM importance sampling

The prototype evaluated weighted sampling in fast Gather. Each 8 × 8 Gather tile built a distribution within each stratum from the
center receiver's estimated unoccluded contribution. The distribution reserved 25% for uniform sampling, and Gather compensated by
the actual selection probability. The prototype was removed after testing. Fast Gather uses uniform stratified sampling with eight
samples by default.

Matched Cornell Box captures used 1920 × 1080 at 0 EV, a 960 × 540 Gather, 100% point shadows, and 96 warm-up frames. Median GPU
replay time for sample preparation, distribution building when active, Gather, and resolve was 6.56 ms for uniform 8, 6.99 ms for
weighted 8, and 4.14 ms for weighted 4 on the RTX 3070 Ti Laptop GPU. The totals exclude the point-shadow capture and other passes.
Stationary floor-contact high-frequency display-luma RMS was 0.31, 0.41, and 0.70 on the 8-bit scale, respectively. Weighted 8 had
lower high-frequency RMS on the three sampled moving frames, while weighted 4 had higher RMS than uniform 8 on all three.
RenderDoc verified positive probabilities and normalized strata in all 8,160 tiles for the observed weighted captures.
D3D12 GPU validation reported no warnings or errors while switching sampling modes and Gather resolutions at 641 × 361. Captures,
GPU timings, and image measurements are under `engine/build/checks/rsm-importance/final/`.

### GPU-local Point RSM visibility buffers

The node and triangle SRVs now use DEFAULT heaps. The Direct queue copies their data from temporary upload buffers when the
visibility BVH changes. Upload staging is kept alive by the command-list pool until the submission completes, and the RSM pass
continues to retire replaced shader buffers against the frame fence.

On the RTX 3070 Ti Laptop GPU, the matched Cornell Box Gather at 960 × 540, eight uniform samples, 0 EV and 100% point shadow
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

The Cornell Box comparison used Release on the RTX 3070 Ti Laptop GPU, 1920 × 1080 output, 960 × 540 Gather, 0 EV, and 100% point
shadow strength. Median Gather-only timings from five RenderDoc replays for 4, 8, and 16 uniform samples were 3.44, 6.21, and
11.72 ms with bounce visibility and 0.15, 0.21, and 0.33 ms with it disabled. At eight samples, checkerboard changed Gather from
6.45 to 5.74 ms in the stationary capture and from 5.75 to 5.22 ms in the sampled camera-motion frame. Reuse reached 50% and 34.1%
of valid pixels. The tested stationary contact crop had slightly stronger high-frequency variation with checkerboard.

An opaque panel moved between the red wall and the matte sphere. The BVH revision reset history, so both modes traced all pixels.
The measured frame was 6.23 ms with regular Gather and 6.24 ms with checkerboard, and all three sampled display frames matched byte
for byte. Showcase Release built without warnings, and D3D12 GPU validation reported no warnings or errors through mode toggles,
camera motion, and BVH updates at 641 × 361. Captures and comparison data are under `engine/build/checks/rsm-checkerboard/`.

#### Stationary Gather cost

The Release follow-up used the same Cornell Box settings at eight uniform samples. RenderDoc replayed each of two consecutive
frame phases seven times after warm-up. The table reports the mean of the two phase medians. Separate instrumented captures
counted waves with at least one valid Gather pixel entering the fresh-trace branch.

| Update pattern | Reused pixels | Waves entering fresh trace | Gather with visibility | Gather without visibility |
| --- | ---: | ---: | ---: | ---: |
| Full update | 0% | 100% | 6.51 ms | 0.206 ms |
| Checkerboard | 50% | 100% | 5.76 ms | 0.194 ms |
| Alternating 64 × 16 pixel tiles | 50% | 50% | 4.00 ms | |

All valid checkerboard waves mixed fresh and reused pixels. The tile experiment kept the same traced pixel fraction with no
mixed waves and reduced Gather time by a further 30%. Disabling visibility removed about 5.56 ms from checkerboard Gather,
including the traversal and its associated shader work. These timings do not split instruction cost from memory stalls.
The tile pattern ran only in an isolated shader copy for GPU timing. Captures and replay results are under
`engine/build/checks/rsm-gather-cost/`.

#### 64 × 16 tile update pattern

**Render → Passes → Point light RSM → Update pattern** offers **Every pixel**, **Checkerboard**, and **Tiles 64x16** when
temporal accumulation is enabled. Tiles alternate in Gather coordinates and reuse only compatible history from previously
traced pixels. Missing history traces the normal sample count. Switching patterns resets history.

The comparison rendered 49 consecutive Indirect Only frames per mode from the same camera poses, with a lateral motion
of up to 0.42 m and a yaw of up to 8°. Both runs used eight samples, 1920 × 1080 output, 960 × 540 Gather, 0 EV,
100% point shadow strength, and bounce visibility. SSGI and SSR were off to isolate RSM. Gather timings come from
one stationary and six moving frame captures, with seven counter replays per capture and the first two discarded.

| Update pattern | Stationary Gather | Moving Gather (median) | Moving history reuse (median) |
| --- | ---: | ---: | ---: |
| Checkerboard | 5.35 ms | 5.35 ms | 34.6% |
| Tiles 64 × 16 | 3.85 ms | 4.20 ms | 42.4% |

Tiles reduced Gather time by 28% in the stationary frame and 22% in the sampled motion. Both modes retained local grain
around the matte sphere and on surfaces entering the view. The comparison showed no visible tile grid. The luma change
in the cross-mode difference at nominal tile seams was within 1% of the change at adjacent rows and columns in the
central crop. The median per-frame mean absolute luma difference across modes was 0.39 on the 8-bit output scale.
The results cover this camera path. Capture files, the split-screen animation, and measurements are under
`engine/build/checks/rsm-tiles/`. Showcase Release built successfully. D3D12 GPU validation at 641 × 361 reported zero
warnings or errors when switching update patterns and toggling temporal accumulation.

### Multi-light Point RSM and camera order

Cornell Box has a second, blue fill light that can be enabled under **Render > Lights > Point lights**. It starts disabled to preserve the
single-light comparison preset. At 1920 × 1080, 0 EV, 100% shadow strength and half-resolution Fast Gather, the ceiling-only and fill-only
captures each used eight samples per Gather pixel. The combined capture used four samples for each light. Indirect Only showed both contributions.
With both lights enabled and **Max RSM lights** set to one, the capture matched the closer, fill-only image byte for byte.

With the point shadow budget set to one, the nearer light owned the cubemap. Moving the camera changed the selected light. Direct Only also
matched byte for byte with tiled and untiled lighting across multiple mask words. Release Showcase and Editor builds passed. D3D12 GPU
validation reported zero warnings or errors at 641 × 361, including a three-light Gather and full-resolution reference capture. Evidence is
under `engine/build/checks/multi-point-rsm/`.

### SSGI elevation sampling

The Release comparison on `cornell_box_spheres` used the scene camera, 1920 × 1080, 0 EV, 100% point shadow strength,
and eight IGN rays. SSR and TAA were disabled to isolate diffuse GI. Luminance is measured in linear HDR before tone mapping.
The mean in a 5 × 5 floor patch centered at `(850, 975)` was 0 with direct lighting alone, 0 with SSGI at 1 m,
0.0394 with SSGI at 3 m, and 0.0571 with half-resolution RSM at eight samples. The recorded Cycles one-bounce value is 0.0807.
At `(825, 963)`, 3 m SSGI already gives 0.0554 against the recorded Cycles value of 0.0305. A single gain cannot match both patches.
The point-light attenuation difference still applies to the comparison with Cycles.

The SSGI ray sequence now shifts within the equal-area elevation strata as well as rotating in azimuth. After 128 stationary
frames at 3 m, the rear-wall strip at `x=815..1099, y=330..619` shows weaker horizontal bands. The RMS residual of its
row-mean indirect luminance against the rows 12 pixels above and below fell from 0.02684 to 0.00788. The mean dropped from
0.332 to 0.330, and direct HDR was byte-identical. Ray count, trace range, and probe spacing are unchanged.

The nine matched moving poses stepped sideways by 0.025 m and yawed by 0.7° per frame. The median RMS band residual on the
rear-wall strip at `x=825..979, y=310..604` fell from 0.03937 to 0.01127. With temporal accumulation disabled, the stationary
frame and all nine moving frames matched byte for byte in the filtered indirect target. DXC compiled with the Debug, Release,
and Deploy optimization and debug-info flags. GPU cost and the outdoor scenes remain unmeasured for this change.
The stationary and motion A/B previews are under `engine/build/checks/cornell-ssgi-elevation/`.

### Hybrid SSGI and Point RSM

**Render > Passes > SSGI > Hybrid with Point light RSM** enables the blend when both passes are active and a Point RSM capture is available.
The filtered fraction of accepted screen hits weights SSGI. Hits near the viewport boundary fade smoothly, and dark hits still count.
The composite blends the two material-weighted HDR outputs. Without a capture, SSGI supplies the result. The default is off.

The Release run used `cornell_box_spheres` at 1920 × 1080, 0 EV, and 100% point shadow strength with SSR and TAA disabled.
SSGI used eight IGN rays at 3 m. RSM used eight samples, half-resolution Gather, bounce visibility, and one ceiling light.
After a 24° turn and a 0.15 m lateral move, the red wall occupied only a sliver at the left of the frame. In a 13 × 13 patch on
the shaded side of the matte sphere centered at `(105, 925)`, mean linear HDR luminance was 0.00096 with SSGI, 0.05131 with RSM,
and 0.05000 with Hybrid. Red minus green was −0.00057, 0.02508, and 0.02441 respectively.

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

The Release checks used 1920 × 1080, 0 EV, 100% point shadow strength, eight SSGI rays at 3 m, and eight half-resolution RSM samples.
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

In `many_lights`, the four-light RSM budget retained the same captures over the 0.65 m, 8° camera move. The far gallery crop in four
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

In Release on `many_lights`, the comparison used a stationary 1080p camera, 960×540 Fast Gather, 0 EV, 100% point-shadow strength,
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

On the RTX 3070 Ti Laptop GPU in Release, each run moved the camera 0.65 m sideways and yawed 8° over 60 frames at 1080p.
Fast Gather ran at 960×540 with temporal accumulation, bounce visibility, 0 EV, and 100% point-shadow strength. All 61 camera
poses rendered 96 point shadow maps and captured the same four lights for RSM in the same order. GPU timings came from separate
passes over the same camera path with readbacks disabled. PointShadow took 2.05–2.10 ms at the median.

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

Matched Release runs at 1080p used one point light, 960 × 540 Gather, temporal accumulation, 0 EV and 100% point-shadow strength.
The table compares two-frame luminance deltas on reprojected matte-sphere points during a 0.24 m, 4° camera move. GPU times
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
pixel at 960 × 540 with temporal accumulation and 100% point-shadow strength. The 256-candidate still matched the previous capture
byte for byte. The full-resolution diagnostic evaluated each entire pool with visibility and without temporal history.

Relative to 256 candidates, 1024 reduced the full-resolution floor luminance residual after an 11 × 11 box filter by 16%. The
bands are visibly softer in the diagnostic image. Fast Gather with 1024 candidates increased two-frame luminance delta RMS on
tracked sphere points by 27% at eight samples and 24% at sixteen. With 512 candidates those motion deltas were within 1% of
the 256-candidate results. The tested pool sizes were scoped to the benchmark. The matched captures, timing runs, and analysis are
under `engine/build/checks/cornell-rsm-pool-density/`.

#### RSM history length debug view

The Debug View menu displays effective Fast Gather history length from the accumulated irradiance alpha channel. Red indicates
one frame, green indicates the 32-frame cap, and black indicates unavailable history. The view uses the Gather texture directly
and draws at the current viewport size.

The matched Cornell Box run used a 256-candidate pool, eight samples, 960 × 540 Gather and 100% point shadows. The median effective
length stayed at 32 on 1,872 matte-sphere points and 676 floor points, including the five percent largest luminance changes during
the camera move. The visualized history shortened along object silhouettes and newly exposed surfaces. The captures and measurements
are under `engine/build/checks/cornell-rsm-history/`.

#### Fast Gather defaults

Fast Gather defaults to the full render resolution (1920 × 1080 at 1080p) and 16 samples per captured light. The Debug Menu exposes
the Gather resolution and sample count.

#### Contact-hardening direct shadows

Point-light PCSS estimates the blocker separation in the existing depth cube and filters according to the source radius in meters.
Narrow footprints use the existing PCF filter. Cornell Box Spheres authors a 0.35 m source radius for its ceiling light. Older point
lights have a zero source radius and use PCF. The Point shadows pass settings can switch all point lights to PCF for comparison.

Directional lights default to the existing PCSS implementation with a 1° angular radius. The Editor persists the selected filter
and angle. Both shadow passes offer Unfiltered for comparison. It reads one nearest depth texel per sample with the existing bias.

The Release comparison used the scene camera at 1920 × 1080, 0 EV, 100% point-shadow strength, and Software Pixel GI with REBLUR.
The initial sparse PCSS filter produced visible bands. Bilinear-weighted blocker samples and 48 weighted visibility taps smooth
the transition at 0.35 m while retaining the dark floor contact under the matte sphere. At 0.70 m the near-contact area still
loses contrast. On the RTX 3070 Ti Laptop GPU, median Deferred Lighting time was 0.38 ms for PCF, 1.02 ms for the initial PCSS
and 1.77 ms for the refined PCSS at 0.35 m. With GI disabled, PCF and PCSS with a zero source radius produced identical final frames.

The Release Editor and Showcase builds, deferred lighting shader variants, and directional resolve and culling shaders passed.
Directional Unfiltered, PCF and 1° PCSS were captured in `test_pbr_material` at +1 EV. Captures and logs are under
`engine/build/checks/point-shadow-pcss/`.

### Second diffuse bounce in Software Pixel GI

The Pixel Rays settings expose one or two diffuse bounces and default to one. The second ray starts at the first hit, samples a
cosine-weighted hemisphere, and evaluates the directional light and its visibility at the second hit. The combined signal uses the
same REBLUR pass and first-hit distance as the single-bounce mode. Switching modes resets GI history.

The Intel Sponza Release comparison used one primary ray per pixel at 1920 × 1080, 0 EV, and sunlight only. Under the right arch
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
The denoiser histories reset when the effective tracing method changes. Linear remains the default; its range is 0.2–3 m.
The hierarchical range is 0.2–20 m. The hierarchy is profiled separately under Indirect Diffuse or standalone SSGI.

Upstream: https://github.com/GPUOpen-Effects/FidelityFX-SSSR/blob/master/ffx-sssr/ffx_sssr.h

The Intel Sponza Release comparison at 1920 × 1080, 0 EV, one diffuse ray, one diffuse bounce and REBLUR used the same
camera for 30 measured frames after 24 warmup frames. Hybrid reflections were enabled in every case. GI times include
the hierarchy generation, primary rays and surface lighting.

| Method | GI GPU median | Screen trace | Depth hierarchy | Active BVH primary rays saved |
| --- | ---: | ---: | ---: | ---: |
| Software GI | 41.67 ms | — | — | — |
| Linear 3 m | 41.68 ms | 1.47 ms | — | 5.6% |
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
Final difference stayed within 0.264–0.294/255. The displayed mean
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
the fixed camera and 0.175–0.265/255 during motion.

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
0.467–0.471/255, compared with 0.802–0.824/255 for Half. Cornell Box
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
were 0.452–0.485/255 for 2x2 and 0.610–0.631/255 for 4x4. Static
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
