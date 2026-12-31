# 093 — Deferred decals and ray hit materials

- Date — 2026-12-28
- Status — in progress. Static base color implemented for raster and software ray hits. Four-view HDR comparison and independent G-buffer and hit shading checks complete. Matched surface-layer and isolated diffuse and reflection checks remain open. The [conservative grid pruning check](096-dxr-backend.md#bounce-shading-and-decal-grid) covers the shared raster and ray index on Intel Sponza.
- Related work — [M3 and M6](../Roadmap.md#current-implementation-snapshot), [lighting](../../docs/rendering.md#lighting-and-visibility), [software GI](040-cornell-gi-comparison.md#software-gi-milestone)
- Authorization — design the feature and its integration with Ray Hit Lighting, then implement Intel Sponza mesh decal base color for raster, Software GI and Software Specular at every surface bounce.

## Outcome and scope

Dirt painted on stone must affect the stone seen by the camera, the color it bounces onto the floor, and its appearance in a mirror even outside the viewport. Share the surface evaluation code between two consumers. Start with static mesh decals and linear base color. Extend to box projectors, movable decals and PBR channels after measuring the first version.

A material layer and a light-transmitting sheet have different transport. A painted mark changes the receiver once at each interaction. It casts no separate shadow and does not move the surface. A thin sheet may attenuate multiple ray segments. Keep glass, fabric, foliage cutouts and other surfaces on their existing paths. Separate transmission support requires a different design.

## Current implementation

- The single-mesh binding in .bscene and .bmodel accepts an optional `render_role`. The default is `surface`. The three Intel Sponza floor overlays explicitly select `mesh_decal`. Asset GUIDs, geometry and material bindings are unchanged.
- [Geometry](../../engine/source/render/source/passes/geometry/geometry.cpp) schedules [Deferred Decals](../../engine/source/render/source/passes/geometry/meshdecalpass.cpp) on Direct when a G-buffer and decals are present. The pass builds the [CPU index](../../engine/source/render/source/passes/geometry/meshdecalgrid.cpp) from the prepared draw snapshot during setup. Scene layout and decal transforms invalidate it. A camera-only change reuses the buffers. A separate upload pass feeds both raster and ray consumers through declared buffer dependencies. Old buffers retire on the last direct fence.
- The [HLSL query](../../engine/shaders/geometry/mesh_decal_query.hlsli) uses 25 cm cells, 5 cm depth, 0.5 mm front tolerance and a 0.70 facing cosine. A single descriptor table in space 4 holds three grid SRVs followed by a variable number of distinct base color textures. All layers retain scene order. The current implementation folds material factors and vertex colors into triangle records. One binding is one layer, including at edges. Independent overlaps require separate bindings.
- The raster path uses existing depth, face normal and unlit data. Every lit G-buffer surface that passes the projection tests is eligible, including terrain. There is no receiver mask yet. The shader returns straight RGB for the sRGB target with preserved coverage. [Ray materials](../../engine/shaders/raytracing/ray_material.hlsli) use the unbiased hit and the same geometric tests, then blend the premultiplied layers before material decoding. The query uses explicit screen gradients for raster and the incoming ray cone with decal UV gradients for hits.
- Hit lighting and Full BRDF sampling use paired shader permutations with and without the grid. Every material consumer declares its own grid reads in the graph. Screen hits already include the raster layer. Shadow, miss and terminal visibility queries require no surface lookup. Each path checks the grid revision when accepting history.
- Remaining sections describe the target architecture. Separate material tables, chart splitting, custom receiver filters, priority controls, asynchronous index generation and box projectors are future work.

## Data flow

```mermaid
flowchart TD
    A[Explicit mesh slot or box projector] --> B[RenderScene decal snapshot]
    B --> C[Spatial index, instances, texture table]
    G[G-buffer] --> D[Deferred Decals]
    C --> D
    D --> E[Resolved G-buffer]
    E --> F[Deferred lighting, screen GI, SSR and primary ray setup]
    H[Opaque BVH closest hit] --> I[Base material and world position]
    I --> J[Apply the same surface layers]
    C --> J
    J --> K[Hit lighting and bounce sampling]
    K --> L[Indirect diffuse and specular]
    F --> L
```

The camera pass and the ray path query the same frame snapshot. Neither requires a readback. A camera-visible pixel uses the resolved G-buffer. A world-space hit requires no projection into the camera. A screen hit that consumes already shaded data must not apply the layer a second time.

For example, a ray from a floor tile strikes a dirty wall. Find the wall in the existing BVH. Query the layers at the wall point, then evaluate the illuminated wall with its new base color. The floor receives that outgoing radiance. Its own albedo is applied at the floor interaction. A mirror looking at the same wall sees the same mark even if the camera faces away from the wall.

## Scene and asset contract

- Give an individual mesh slot in [MeshRendererComponent](../../engine/include/engine/scene/actor.h) an explicit rendering role, initially Surface or MeshDecal. One component can have several slots. Preserve its mesh, material, local transform and object identity. Add a separate projected decal component later for boxes placed without a mesh.
- Store the optional role and parameters with the binding in the versioned model or scene component payload. Older payloads default to Surface. Preserve instance overrides, asset GUIDs and dependencies through save, reload and Deploy. Reuse existing .bmesh, .bmat and .btex assets. No new image container is necessary.
- Select only the three intended Sponza bindings during migration. The LOD0 triangle counts from the cooked meshes are 2,660, 4,512 and 966. The two triangles of master_material_dirt_decal are a separate sample. Neither the material name nor BLEND nor the presence of an alpha texture opts an asset in at runtime.
- A converted binding enters exactly one decal list. It bypasses opaque and forward submission, depth, shadow casting, camera-driven mesh LOD and the opaque BVH. Its receiver stays on its normal path. Preserve a separate diagnostic baseline with the original forward representation. Never draw the original overlay on top of the resolved decal.
- Per binding retain a stable ID, ordering priority, transform, material reference, opacity, channel mask, projection depth, facing threshold and receiver mask. Store texture references by asset ID on disk and by snapshot-local descriptor index on the GPU. Enable custom receiver masks only when both consumers can read them.
- Keep the first receiver set simple. Allow lit, opaque or masked mesh surfaces with valid depth and compatible orientation. Skip sky, unlit and unsupported surfaces. Where geometry types or receiver masks cannot be distinguished from existing MRTs, add a conditional receiver-class attachment and matching ray-side metadata. Preserve existing coverage and flag channels. Material layers never write depth or velocity.

## Shared surface query

Use world position P, geometric normal Ng, receiver eligibility and a footprint. Find overlapping candidate primitives in a sparse 3D grid. A hit lookup is a point query, independent of the number of rays traced to the light. It does not append triangles to the opaque BLAS.

The proposed shared HLSL interface returns layer data without reading the receiver's color. This lets the raster adapter use fixed-function blending and the ray adapter use the same weights in shader code.

```text
DecalQuery  = { worldPosition, geometricNormal, receiverMask, footprint }
DecalLayers = { premultipliedBaseColor, opacity }
evaluateDecals(DecalQuery, DecalScene) -> DecalLayers
```

**Mesh decal.** Preserve the mesh UVs. Transform each source triangle into a shallow prism directed toward its receiver. For an outward unit face normal N and triangle vertex A, compute `d = dot(A - P, N)`. Require a signed depth inside the prism and compatible `dot(N, Ng)`. Project `P + d * N` onto the triangle, test barycentric coordinates and interpolate the authored UV and vertex tint. Reject degenerate triangles. Preserve facing under negative and nonuniform scales. Use a half-open edge rule. For a connected sheet choose one valid projection by smallest absolute distance and stable triangle ID. Split independent overlapping charts into separate layers.

**Box projector.** Transform P to local box coordinates, test bounds, receiver and facing, then derive UV from the projection plane. The footprint and the material blend are shared with the mesh path. A box is suitable for a new stain, bullet mark or editor brush. Replacing each Sponza floor mesh with one box would discard its authored mapping.

**Composition.** Sort layers in ascending order of priority, stable instance ID and chart ID at index build time. Resolve adjacent triangles within a chart before blending. Sample texture RGB as linear color and alpha as a linear mask. Use the material factor, vertex color and instance opacity once.

```text
a = saturate(texture.a * factor.a * vertex.a * opacity * fade)
C = texture.rgb_linear * factor.rgb * vertex.rgb
P_layer = a * C + (1 - a) * P_layer
A_layer = a     + (1 - a) * A_layer
base_out = P_layer + (1 - A_layer) * base_in
```

Initialize P_layer and A_layer to zero. A zero mask leaves the base material unchanged. Derive raster gradients from world-position differentials on the receiving surface and the decal UV Jacobian. Reject differentials crossing depth discontinuities. For rays use the existing ray cone footprint with the **decal's** UV Jacobian and texture dimensions. Test equal footprints explicitly. Equal world positions alone need not select equal mip levels.

## Index and lifetime

[RenderScene](../../engine/source/render/source/renderscene.cpp) publishes an immutable DecalScene snapshot to the frame. A CPU job rebuilds affected static cells when decal geometry, ordering, projection bounds or transforms change. A tint edit only updates material data. Camera motion only affects optional screen culling. Future moving projectors can use a separate dynamic index, merged with static candidates in the same total order. Retain all layers needed by off-screen rays.

| GPU data | Contents |
|---|---|
| DecalCells | Sparse hash slots with full signed int3 key, occupied flag, first reference and count |
| DecalReferences | Sorted 32-bit primitive IDs per cell |
| DecalTriangles | World-space plane, projection and interpolation data, parent instance and chart IDs |
| DecalInstances | Stable order, transform, receiver filters, material index and layer parameters |
| DecalMaterials and textures | Factors and GPU texture views independent of opaque RT material packing |

Insert each primitive in every cell touched by its padded prism AABB. Use `floor(P / cellSize)` for both negative and positive coordinates. Resolve hash collisions by probing and exact key comparison. Never clamp candidate counts. Keep a conservative large-primitive list for objects exceeding a reference budget and merge it in order without duplicates. Handle capacity failures explicitly. Dense cells may need a finer local index after profiling.

Use common C++/HLSL layout declarations, read-only bindings and a separate descriptor range for decals. [Opaque RT material packing](../../engine/source/render/source/raytracing/raytracingmaterials.cpp) may have no slot for a decal texture. Register the actual resources and their upload dependencies with Render Graph. Publish buffers, texture views and transforms together. Retain prior versions until the last consuming queue fence completes via UniqueBuffer and deferred release. Editing a decal alone must not rebuild the opaque BVH. With no decals, omit the pass, buffers, descriptors and query path.

## Raster integration

1. In [Geometry::addPasses](../../engine/source/render/source/passes/geometry/geometry.cpp), schedule Deferred Decals on Direct after the last G-buffer recording list and before the first material consumer. Skip the clear-only branch. Depth-only work can remain independent.
2. Start with a full-screen triangle. Reconstruct P from depth using the frame's jittered camera. Read geometric normal XY, unlit classification and receiver class. Discard ineligible pixels and empty results. Later, cull screen tiles conservatively if needed. A screen tile list cannot replace the world index.
3. Preserve GBufferAlbedo through a [read and write dependency](../../engine/source/render/source/rendergraph/rendergraphbuilder.hpp) on [the first FrameGraph color attachment](../../engine/source/render/source/rendergraph/framegraph.cpp). Declare the read of `colors[0]` without a state and the write with `kRenderTarget`. Keep it as a loaded sRGB render target throughout the pass. Do not clear it or sample it as an SRV while bound for writing. Return `float4(P_layer / A_layer, A_layer)` for positive coverage. Existing [kAlphaRgb](../../engine/source/render/source/interface/d3d12/d3d12pipelinestate.cpp) applies straight alpha to linear RGB and retains destination alpha. No extra full-resolution color buffer is needed for this step.
4. Feed the resolved result into deferred lighting, screen-space sources, GI and reflections. Show the actual dependency in Render Graph and the resolved albedo in Render Targets. Keep the input albedo only when a diagnostic explicitly requests it.

For additional channels use an explicit material resolve with distinct source and destination attachments, or evaluate a transient decal buffer during G-buffer generation. Decide after measuring bandwidth. Respect the [MRT contract](../../engine/shaders/geometry/gbuffer.hlsli). Blend tangent-space detail in a consistent world frame with mirrored UVs handled, normalize and guard the geometric hemisphere. Update world normal XYZ, filtered roughness W, source roughness and metallic RG, explicit F0 semantics and the directional-hit flag together when affected. Preserve geometric normal XY, offset Z, coverage, motion, depth and unlit classification. Base color alone leaves all other channels untouched.

## Ray Hit Lighting integration

Pass the unbiased world position and geometric normal from [getRayHitSurface](../../engine/shaders/raytracing/ray_surface.hlsli) to [loadHitMaterial](../../engine/shaders/raytracing/ray_material.hlsli). Apply the shared layer evaluation **after** base maps and vertex factors and **before** decodeHitMaterial computes diffuse color, F0 and indirect reflectance. The untextured receiver's early return must take the same path. Keep valid dark-hit shortcuts and the unlit policy.

| Consumer | Contract |
|---|---|
| [Primary hit](../../engine/shaders/lighting/indirect/primary_lighting.hlsli) | Use the resolved hit for the sun and point lights, direct GGX, diffuse reflectance and shared-path weighting in GI and Software Specular. |
| [Continuation generation](../../engine/shaders/lighting/indirect/ray_generation.hlsl) | Use the same material and footprint for the BRDF mixture probability, sampled direction, PDF and throughput. Keep geometric bias independent of painted detail. |
| [Later hits](../../engine/shaders/lighting/indirect/bounce_lighting.hlsli) | Evaluate at every new surface interaction. Respect throughput already applied by private paths. |
| [Hit reuse](../../engine/shaders/lighting/indirect/hit_lighting_cache.hlsli) and [sky](../../engine/shaders/lighting/diffuse/software_gi_sky.hlsl) | Share incident light and visibility only under compatible proposals. Apply the material per hit. Check effective shading normals and reuse eligibility before enabling normal decals. |
| Shadow rays, sky misses, SSR and SSGI | A painted layer adds no occlusion or extra rays. Keep sky radiance unchanged on miss. Screen paths consume the resolved surface exactly once. |

Keep the first version static. On edits, publish a new decal revision and reject stale material-dependent reuse. Cover indirect changes outside the old and new projected bounds, including mirrors. For dynamic decals, validate history rejection against a reset reference before enabling movement. Avoid resetting all denoisers on every transform.

## Plan

| Step | Deliverable | Exit check |
|---|---|---|
| D0 | One painted wall, a plain receiver, a mirror and matching Cycles surface material. Implement a CPU reference query and validate the three Sponza bindings. | Indexed queries match brute force, including seams, overlap and thin walls. |
| D1 | Static mesh registration, serialization, GPU scene, shared evaluator and base-color Deferred Decals pass. | Resolved albedo matches the reference. No duplicate draw or change to unrelated BLEND, depth or shadows. |
| D2 | Hit material evaluation in diffuse and specular paths, reuse audit, debug views and comparisons. | The off-screen mark appears in the mirror and changes bounced light. Both paths agree at identical inputs. This is the first usable milestone. |
| D3 | Projected boxes, editor placement and dynamic updates. Then extend channels one at a time, starting with roughness and normals. | Repeat the same checks with movement and material changes. Include rough reflections and grazing angles. |

C++ owns binding roles, serialization, index construction, uploads, lifetime, pass registration and diagnostics. HLSL owns a shared query, projection, filtering and composition module with thin raster and ray adapters. Keep traversal kernels and third-party code unchanged.

## Acceptance criteria

- A uniform linear receiver of 0.8 with decal color 0.2 and final alpha 0.35 yields 0.59 in both paths before output quantization. Compare the sRGB target after the same encode, quantize and decode. Require agreement within one stored code value per channel for the constant fixture. Test zero and full alpha, a textureless receiver, mirrored scale, a shared edge, two ordered layers, negative cell coordinates and deliberate hash collisions.
- No layers produce the baseline frame and no new scene allocations. Original BLEND glass and cutouts remain unchanged. No secondary ray count increase is required. BVH topology must stay unchanged when editing layer properties.
- Validate both rendering paths with depth prepass on and off, off-screen receivers, diffuse-only and full BRDF continuations, caches on and off, and hybrid screen hits transitioning to ray hits. Check scene reload and Deploy. Require no unsafe attachment access, stale descriptors or duplicated shading.
- Debug controls distinguish original forward baseline, no decal, deferred only and deferred plus hit evaluation. Expose coverage, chosen instance/chart, opacity, selected mip, candidate count and final hit base color. Include an off-screen ray probe. Diagnostic overrides are independent of shipping quality choices.
- Compare the Arcade and Columns floor regions first, then Balcony and Court. Hold camera, 1920 × 991 output, 0 EV, sun, texture LOD policy, history warm-up and each renderer's seed fixed. Start with sun only and one diffuse bounce. Then test sky and two full BRDF bounces. Report linear Y before tone mapping, signed error and absolute error against both Cycles variants. Compare the same material weighting in both engines. Never interpret a denoiser change as material agreement.
- First compare the same four views with mesh decals off and on against Cycles. Use one display transform for the whole comparison and inspect the same shadow crops with a shared exposure lift. Check color, contrast, floor detail and bounce lighting alongside the linear luminance errors. Use a matched surface-layer reference to investigate differences in transport.
- After visual review, measure index build and upload CPU time, GPU pass times for raster and affected hit stages, total frame time, candidate mean/p95/max and incremental GPU bytes separately. Compare identical views with image readback disabled for timing.

## Appendix A. Evidence and reference policy

The Intel Sponza reference uses a BLEND mesh with a tint alpha of 0.35 times a texture mask. The imported sheets can affect both the segment from the floor to a sunlit wall and the shadow segment from the wall to the sun. [Draw classification](../../engine/source/render/source/staticmeshdraw.cpp) places BLEND in the translucent list. [Lighting](../../engine/source/render/source/passes/lighting/lighting.cpp) supplies the opaque mesh prefix to [Indirect Diffuse](../../engine/source/render/source/passes/lighting/diffuse/indirectdiffuse.cpp). This explains why raster visibility alone does not make this material visible to software rays.

Previous Cycles CPU controls changed the following switches while retaining camera visibility. Values are mean linear Y × 1,000 of the material-weighted diffuse indirect pass, sun only, one bounce.

| Secondary visibility of the three floor decal objects | Filter Glossy | Arcade | Columns |
|---|---:|---:|---:|
| All rays | 1 | 3.090 | 2.837 |
| Exclude diffuse and glossy rays | 1 | 3.369 | 3.132 |
| Exclude shadow rays | 1 | 3.391 | 3.199 |
| Exclude both | 1 | 3.760 | 3.608 |
| All rays | 0 | 3.364 | 3.080 |
| Exclude both | 0 | 4.119 | 3.927 |

These are diagnostic controls at 480 × 240, 16 spp, seed 37, with original floor and decal textures and other maps limited to 1,024 pixels. The changes interact. They are not a target percentage for a brightness correction. The earlier full-resolution reference and the previous Boreal readbacks use different sampling.

Keep three references for validation.

1. Preserve the original Cycles sheets as the artistic reference and reproduce the secondary-visibility control at full resolution.
2. Build a matched Cycles **surface** reference with the same mask, UV projection and material mix on the receiver. Remove the corresponding sheets from all ray paths. Use this reference for correctness.
3. Retain the untouched Boreal baseline. Compare base color, first-bounce raw diffuse, denoised GI, reflection and final HDR separately. Hold Filter Glossy fixed within each comparison.

A base-color change cannot reproduce two traversals of an alpha sheet or independently darken a dielectric highlight. Never multiply illumination by a global factor or square opacity to fit the reference.

## Appendix B. CPU estimate for Sponza

A local check used the three original glTF meshes transformed to world space, matching their cooked LOD0 triangle counts. For each triangle, extrude 5 cm back along its face normal and pad the AABB by 0.5 mm on each axis. Count candidate IDs at 155,224 saved sun-visible secondary hit positions from shaded floor receivers, including empty queries. Arcade has 44,314 samples and Columns has 110,910. The last column counts the largest list anywhere in the index.

| Cell edge | Occupied cells | References | Arcade mean / p95 | Columns mean / p95 | Max |
|---|---:|---:|---:|---:|---:|
| 25 cm | 17,147 | 72,702 | 4.84 / 16 | 4.41 / 14 | 63 |
| 50 cm | 4,483 | 30,429 | 9.00 / 32 | 7.91 / 31 | 114 |
| 100 cm | 1,433 | 17,612 | 22.43 / 96 | 19.18 / 72 | 224 |

Start with 25 cm in Sponza. IDs alone cost 290,808 bytes. The hash table, triangle attributes, other buffers and texture residency are extra. These counts describe this subset of CPU hits only. They give no frame-time estimate.

With barycentric containment, `dot(N, Ng) >= 0.70` and a front tolerance of 0.5 mm, the fraction with a geometric match **before alpha sampling** varied with projection depth.

| Depth | Arcade | Columns |
|---|---:|---:|
| 1 cm | 34.24% | 32.17% |
| 3 cm | 64.08% | 71.79% |
| 5 cm | 65.37% | 75.48% |

At 5 cm, 11.88% and 10.19% of queries accepted multiple triangles. Check chart overlap and thin walls before choosing per-binding depths. Keep 3 and 5 cm as calibration cases. The CPU probe used inclusive edges. Production coverage needs the deterministic edge rule above.

## Verification and continuation

The previous local controls are in `engine/build/sky-split/hit-study/results/scene.csv`. The probe used the local `recv2.npz`, `hit2.npz`, `recv3.npz` and `hit3.npz` files, the Sponza source meshes and `multiview/cameras.json` under the same experiment root. Generated experiment data is local and may be absent on another checkout.

### 2026-12-28 — Static mesh decals

- Release Showcase and Editor built. DXC compiled VS and PS for shader model 6.6 with warnings treated as errors. ShaderMake config generation emitted 236 registered stages. CPU permutation and C++/HLSL layout checks passed.
- [Mesh decal CPU test](../../engine/tests/render/meshdecalcheck.cpp) passed for the synthetic wall, mirrored and nonuniform scale, two triangles at a seam, depth, facing, three overlapping layers, large triangles, a malformed index, the actual scene and all three .bmodel files. It found 8,138 triangles in 17,147 cells with 72,702 references. All 626 sampled projections matched exhaustive search.
- The project and scene file-format check passed. A separate CPU editor check placed all three models into a scratch scene, saved and loaded the scene, then exported and reloaded the first group as a new model. Mesh roles survived both round trips.
- A CPU replay of the stored sun-visible hits used the current cooked .bmesh transforms and bilinear BC3 alpha at mip 0, with a 0.35 factor. Nonzero opacity occurred at 59.80% of Arcade and 69.89% of Columns samples. Mean opacity across all samples was 8.05% and 9.63%. These values describe the mask at stored points. No ray shader or light transport was measured.
- GPU run deferred at the user's request. Inspect GBufferAlbedo before and after the pass on Intel Sponza with prepass on and off. Check forward exclusion, thin walls, mask mips, camera movement and D3D12 resource validation. Complete the off-screen mirror fixture and matched Cycles reference alongside D2. No claim about image quality or GPU cost yet.

### 2026-12-28 — Mesh decal base color at ray hits

- Release Showcase built. ShaderMake compiled all 247 stages and the packer embedded 206. The registry requires a decal and a plain variant for every hit material evaluator. Layout checks passed. Offline DXC checks verified 27 affected stages against the expected root signatures. Eleven compute variants and the raster pixel shader bind the grid.
- The CPU fixture checked a matched cone and raster footprint on the mirrored chart and ordered blending across 19 texture indices. All 626 indexed Sponza samples still agreed with exhaustive search.
- A CPU replay reconstructed sun-visible secondary hit positions from the stored study, projected them into the 1920 × 991 camera frustum and evaluated trilinear BC3 alpha with the diffuse ray cone (spread 1/64, minimum incidence 0.25). The table includes all stored sun-visible samples in each region. Counts outside the frustum exclude in-frame occlusions. Mask opacity measures linear layer blending only.

| View | Samples | Mean opacity | Outside frustum | Outside with opacity above 1% |
|---|---:|---:|---:|---:|
| Arcade | 44,314 | 8.04% | 36,107 | 25,192 |
| Columns | 110,910 | 9.52% | 96,338 | 74,307 |

GPU validation remains deferred. Compare direct raster, an off-screen mirror, indirect diffuse and subsequent bounces with caching on and off. The CPU replay cannot establish the GPU shading result or a frame-time delta.

### 2026-12-28 — Four-view HDR comparison against the original Cycles scene

Release x64, Intel Sponza, 1920 × 991, 0 EV, sun 33.3, sky 0.2. Boreal used one diffuse ray per pixel, two Full BRDF bounces, REBLUR, Software Specular with SSR fallback, CSM reuse and both lighting caches. Each view used 80 warm-up frames and a mean of 16 pre-tone-mapping HDR samples. Both variants loaded three decal bindings. Off disabled both the raster layer and ray grid. On enabled both. Neither variant used the old forward overlay. The saved Cycles target averaged two 128-sample seeds with up to eight bounces and the original translucent sheets.

Mean linear luminance Y × 1,000. The last column is the signed difference between the enabled variant and Cycles.

| Region | Off | On | Cycles | On bias |
|---|---:|---:|---:|---:|
| Arcade, shaded floor | 7.588 | 7.336 | 6.320 | +16.07% |
| Columns, shaded floor | 8.170 | 7.811 | 7.378 | +5.86% |
| Balcony, shaded floor at (1080, 583) | 5.845 | 5.633 | 6.196 | −9.09% |
| Balcony, right wall at (1220, 583) | 67.347 | 61.306 | 58.341 | +5.08% |
| Balcony, sunlit tile at (960, 765) | 905.153 | 905.032 | 898.859 | +0.69% |
| Court, all shaded tiles | 10.156 | 9.688 | 9.047 | +7.08% |

Mean absolute log2 luminance error fell from 0.223 to 0.184 EV across 6,443 valid 32 × 32 tiles, weighted equally across tiles. It decreased in all four views. The three balcony probes use 21 × 21 pixels each. On the shaded balcony floor, all ten adjacent 21 × 21 patches in x=1070–1111, y=552–656 became darker. The combined region shifted from +0.33% to −3.59% against Cycles. The illuminated tile barely changed. Inspect the surface-layer reference and the sun shadow edges before changing overall light intensity. This comparison cannot isolate the contribution of secondary rays from visible surface shading.

### 2026-12-28 — Independent raster and ray hit tests

Four fresh Release processes used the same setup, saved Cycles target and regions as the preceding study. The local test build independently controlled the Deferred Decals draw and the grid pointer passed to ray material evaluators. All 256 readbacks passed the recording checks. The four modes recorded respectively 0/0, 1/0, 0/10 and 1/10 raster draws and compute decal bindings per captured frame. These are binding counts, not ray counts. The two repeated control modes reproduced the earlier region means within 0.06%.

| Mean pre-tone-mapping Y × 1,000 | Off | G-buffer only | Ray hits only | Both | Cycles |
|---|---:|---:|---:|---:|---:|
| Arcade, shaded floor | 7.587 | 7.584 | 7.339 | 7.336 | 6.320 |
| Columns, shaded floor | 8.170 | 8.169 | 7.812 | 7.811 | 7.378 |
| Court, all shaded tiles | 10.156 | 9.997 | 9.843 | 9.688 | 9.047 |
| Balcony, shaded floor | 5.845 | 5.844 | 5.630 | 5.629 | 6.196 |
| Balcony, right wall | 67.339 | 61.531 | 67.090 | 61.310 | 58.341 |
| Balcony, sunlit tile | 905.154 | 905.153 | 905.032 | 905.032 | 898.859 |

The mean absolute tile error across the same 6,443 tiles was 0.2229, 0.2041, 0.2022 and 0.1842 EV respectively. Both paths together yielded the lowest error in each view. On the 1,178 shaded floor tiles in Arcade and Columns, raster alone changed Y by −0.019% and hit evaluation alone by −4.018%. On the right wall the respective changes were −8.625% and −0.369%. Ray hit shading increased the existing deficit on the balcony floor. The 42 × 105 patch shifted from +0.38% to −3.61% vs Cycles with both enabled. These are switch effects on final HDR. The raster change also reaches screen-space consumers, and the ray switch affects both GI and reflections. Separate those signals before attributing a change to diffuse transport alone.
