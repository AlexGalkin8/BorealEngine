# Reuse hit materials when emitting BRDF rays

2026-12-29 · [30 FPS validation](../../tasks/094-30-fps.md) · [Earlier courtyard profile](reblur.md#gpu-cost-in-the-courtyard)

**Keep the fused secondary hit shader.** Across four Intel Sponza cameras, the mean of the GPU
medians fell from 30.58 to 29.47 ms. Ray generation plus hit shading fell from 4.18 to 3.15 ms.
These savings preserve two surface hits, the terminal sky query and the Full BRDF sampling model.

## Implementation

- [Trace scheduling](../../../engine/source/render/source/passes/lighting/diffuse/raytracedgitracing.cpp)
  keeps a separate generator at the first hit. Primary lighting runs after its indirect radiance is ready.
  Each secondary surface with a continuation now writes the outgoing ray during hit lighting.
  Both diffuse and specular paths use this schedule. Lambert paths keep the original generator.
- [Continuation shading](../../../engine/shaders/lighting/indirect/bounce_lighting.hlsli) uses the
  same material, texture footprint, mesh decals, geometric and mapped normals as the current hit.
  It adds the direct contribution before updating throughput. It requests a shading normal even on
  surfaces with no visible direct light. Misses, backfaces and unlit surfaces write inactive rays.
- The [sample sequence](../../../engine/shaders/lighting/indirect/raytraced_gi.hlsli) uses the
  original pixel, absolute sample index and outgoing segment number. Sky representatives still
  share only cosine visibility within each sample layer. A representative with zero local weight
  can still serve other paths. GGX and BRDF weights remain private.
- Ray buffers alternate for longer paths. The final sky ray overwrites the shadow scratch buffer
  after both shadow queries. Its source indices are written as UAVs and read on the next pass.
  The graph already declares these buffers across the bounce lists. No new per-ray allocation.
  For two hits with sky this removes one generation dispatch per signal per batch.
- The [permutation check](../../../engine/tests/render/shaderpermutationcheck.cpp) covers both new
  continuations with and without mesh decals, plus rejection of the invalid standalone sky cache flag.

## GPU timing

[Segments and pooled samples](bounce-timing.csv) · Release x64 · RTX 3070 Ti Laptop GPU · 1920 × 1080.
Both trace grids at Half, one sample per receiver, Full BRDF, two hits, REBLUR, 64 SSR steps,
PCSS, Mesh Decals, CSM reuse and both caches enabled. Same four [camera poses](research.md),
0 EV, sky 0.2 and sun 33.3. Fixed simulation step. No HDR readback in the timing run.

| Camera | GPU median before → after | Saved | GPU p95 before → after | Generation + shading | Both bounce groups |
|---|---:|---:|---:|---:|---:|
| Balcony | 28.60 → 27.55 | 1.05 | 29.40 → 28.47 | 3.66 → 2.76 | 12.50 → 11.56 |
| Courtyard | 32.16 → 30.98 | 1.18 | 32.54 → 31.38 | 4.52 → 3.41 | 14.94 → 13.79 |
| Arcade | 30.72 → 29.58 | 1.14 | 32.08 → 30.75 | 4.24 → 3.18 | 14.30 → 13.20 |
| Columns | 30.84 → 29.76 | 1.08 | 30.99 → 29.89 | 4.30 → 3.26 | 14.44 → 13.38 |

All durations are in milliseconds. One private binary alternated the original generator and the
fused path in the same process, before removing the unused fallback code. Warm up with 10 courtyard
segments. Visit the views in table order with ABBA, then reverse camera order with BAAB. Each segment
discards 64 frames and measures 80. Each variant has 320 frames per camera. Compare the entire
generation and shading workload since the fused timer now includes both operations. Bounce totals
include tracing. Frame span runs from the first GPU start to the last GPU end. Telemetry was sampled
independently. Median clocks differed by up to 30 MHz. Avoid extrapolating small timing changes.

In the courtyard, second-surface BVH traversal changed from 6.73 to 6.72 ms and sky BVH traversal
from 2.41 to 2.40 ms. The latter two remain the main tracing costs. The 30 ms GPU working target
still requires about 1 ms here. These static intervals do not establish presentation cadence or
sustained 30 FPS in motion.

## Image checks

[HDR summary](bounce-quality.csv) · [22 regions](bounce-regions.csv) · [Balcony repeats](bounce-repeat.csv)

Compare the original Release renderer with the cleaned production implementation using separate
camera probes. Each repeats the four [motion paths](motion.md) after 64 settling frames with
96 frames in motion and 32 at rest. The comparison measures this change against the corrected
Half profile. Full and Cycles accuracy remain separate checks.

| View | Mean absolute Y error | Signed mean Y bias | Largest absolute regional bias |
|---|---:|---:|---:|
| Balcony | 0.0283% | −0.00485% | 0.1486% |
| Courtyard | 0.0231% | −0.00305% | 0.0475% |
| Arcade | 0.0157% | +0.00032% | 0.0589% |
| Columns | 0.0355% | −0.00142% | 0.0252% |

Y is linear Rec.709 luminance before tone mapping, using means of 4 × 4 pixel blocks. Absolute
error is normalized by the original mean. Region bounds and time ranges are half-open. Key frames
64, 112 and 191 also have full-resolution RGB readbacks. The largest normalized mean absolute RGB
difference was 0.0543% during the turn between columns. The images are close but not bit identical.
Representative selection uses GPU atomics and can vary between runs.

The balcony's mean absolute frame-to-frame change in log2(Y + 0.001) over the last 16 frames
increased from 0.00179 to 0.00188 in the first comparison. Three further matched segments averaged
0.8% lower than baseline. These data do not show a consistent increase in flicker.

[Additional stationary controls](bounce-controls.csv) used 64 settling and 32 measured frames per
case. The Y errors were 0.0165% at three hits on the balcony, 0.0162% at six hits in the courtyard,
0.0077% with the sky cache disabled in the arcade and 0.0139% at four diffuse samples between columns.

## Verification

- Built the Release x64 Showcase solution. The registry check passed with 251 permutations.
  DXC compiled ten affected variants with warnings as errors, including the decal variants.
- A separate instrumented Release probe enabled the D3D12 debug layer and drained the device
  info queue after each frame. Intel Sponza produced no errors or warnings across one, two, three
  and six hits, four diffuse samples, sky cache disabled and Lambert paths.
- GPU-based validation on Cornell Box Spheres produced no errors and one warning, ID 1044 on Depth
  Prepass. ExecuteIndirect can reduce the precision of subsequent resource-state validation.
  This limits the coverage of that check. No validation layer was used for timing.
