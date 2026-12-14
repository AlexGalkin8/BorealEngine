# 041 — Batch depth-only shadow draws

Date: 2026-12-12
Status: complete
Authorization: user request

CSM and ordinary point-light shadow cubemaps share an indirect draw stream
for the static scene meshes. Each cascade or cube face uses its own view
projection and runs one ExecuteIndirect per compatible depth PSO. Masked
draws read their alpha texture and cutoff through the shared material data.
The stream is cached by mesh revision and includes off-camera casters.
Foliage and terrain use direct depth draws. Reflective shadow map capture
submits depth, reflectance, and normals with its material pipelines.

## Verification

Showcase Debug and Release x64 builds and DXC compilation of the opaque
and masked variants passed. Depth readback on the RTX 3070 Ti Laptop
matched the direct draw path bit for bit.

| Scene | Depth compared | Draw submissions before | After |
|---|---|---:|---:|
| test_pbr_material | Directional map | 47 | 3 |
| village_street | Full CSM atlas | 372 | 3 |
| intel_sponza | Full CSM atlas | 1203 | 6 |
| cornell_box_spheres | All six faces | 48 | 6 |
| many_lights | All 72 faces of 12 cubemaps | 2880 | 72 |

The many_lights submission counts cover all 12 depth-only cubemaps. The
CSM atlas comparisons on village_street and intel_sponza ran in Release.
The Debug tests reported zero D3D12 warnings and errors. GPU-based
validation was enabled for test_pbr_material.

On village_street in Release at 1280×720, the steady-state median CPU time spent
recording cascade draws fell from 0.0654 to 0.0042 ms. The median GPU
time for the cascades was 25.08 ms with direct draws and 25.02 ms with
batched draws.

## GPU caster culling

Static mesh bounds are uploaded with the shadow batch and reused across
frames. The directional shadow pass uploads its three light frusta.
Compute resets the indirect counters and compacts the visible commands
into one array per cascade, preserving the PSO ranges. A failed culling
setup falls back to the full batched draw stream for the frame.

At the checked viewpoints, the GPU-generated command counts and
triangle totals were as follows. The triangle totals count submitted
indices before clipping.

| Scene | Meshes per cascade before | Meshes per cascade after | Submitted triangles before | After |
|---|---:|---|---:|---:|
| village_street | 124 | 113, 123, 124 | 2,818,452 | 2,753,116 |
| intel_sponza | 401 | 280, 401, 401 | 11,216,634 | 10,451,464 |

The 2048×2048 CSM atlas matched bit for bit with GPU culling enabled
and disabled in both scenes. A Debug test exercised 13 masked meshes
and both CSM and point-light shadow submission in the same frame.
GPU-based validation reported zero warnings and errors.

Release A/B medians at 1280×720 with 76–78 samples per mode:

| Scene | Cascade raster before | After | Culling compute |
|---|---:|---:|---:|
| village_street | 24.09 ms | 23.46 ms | 0.0092 ms |
| intel_sponza | 50.20 ms | 47.01 ms | 0.0092 ms |

In Intel Sponza the first cascade raster median fell from 16.75 to
13.34 ms. Both farther cascades still contain all 401 static meshes
at the measured viewpoint.

## Receiver-aware CSM culling

Each 16×16 screen tile projects its visible depth samples onto the
cascades they can sample, including the next cascade in the blend
region. The receiver mask uses one 32×32 bit grid per cascade and
includes the PCF or PCSS sampling footprint. A second dispatch projects
the bounds of potential translucent receivers from the GPU instance
buffer. The caster pass keeps each frustum-visible static mesh whose
projected bounds touch any marked cell in that cascade.

The raw atlas preview uses frustum-only culling. The filtered result
also falls back to frustum-only culling when receiver data is unavailable
or the GPU cannot build a complete mask. Foliage and terrain still use
their direct caster draws.

At 1280×720 the resolved opaque shadow visibility matched bit for bit
with and without the receiver mask in village_street and intel_sponza
using PCSS. Both PCF and PCSS matched in test_pbr_material, with no
D3D12 warnings or errors under GPU-based validation. The receiver mask
included the translucent instance bounds in all three scenes.

| Scene | Indirect draws per cascade, frustum only | With receiver mask | Submitted triangles before | After |
|---|---:|---:|---:|---:|
| village_street | 113, 123, 124 | 111, 123, 38 | 2,753,116 | 2,037,962 |
| intel_sponza | 280, 401, 401 | 280, 374, 377 | 10,451,464 | 10,451,362 |

Release A/B medians on the RTX 3070 Ti Laptop at 1280×720
(76–77 measured frames per mode):

| Scene | Directional shadow, frustum only | With receiver mask | Mask build |
|---|---:|---:|---:|
| village_street | 24.34 ms | 17.87 ms | 0.047 ms |
| intel_sponza | 46.61 ms | 46.75 ms | 0.054 ms |

In intel_sponza the rejected commands contain only 102 triangles in
total. The draws carrying most of the geometry still overlap marked cells.

## Empty cascade rasterization

The caster compute pass resets indirect counters for all cascades.
For an empty receiver mask, compaction emits zero draw records in that
cascade. The command list submits the same indirect ranges using their
GPU-generated counts. Direct draws still use the regular shadow pipelines.

The predication experiment in test_pbr_material at 1280×720 used a temporary
125 m cascade distance to produce two empty cascades. With direct
draws, the skipped tiles retained their clear values and the resolved
shadow texture matched the unpredicated frame bit for bit. The 47
indirect draws in the active cascade also produced identical atlas
depth and shadow visibility. GPU-based validation reported zero
warnings and errors during the measured frames.

On the same 1280×720 Intel Sponza viewpoint all three predicates were
active. The 280, 374, and 377 indirect draws produced bit-identical
atlas depth and resolved visibility with predication enabled and
disabled.

The village_street camera route had 195 poses. Release measurements
at 1280×720 on the RTX 3070 Ti Laptop paired four passes per mode,
keeping the receiver mask and caster compaction enabled throughout.
Mean GPU time for the full directional shadow pass was 12.886 ms
without predication and 12.865 ms with it. Mean savings across the four
pairs ranged from -0.060 to +0.200 ms. Every measured caster used the
compacted indirect path, where an empty cascade already emits zero
draw records. The pass now relies on these indirect counts.

After removing predication, the same 195 camera poses produced zero
indirect draws for the second cascade at 72 poses and the third at 179.
The set of non-empty cascades matched the previous receiver mask at every pose.
