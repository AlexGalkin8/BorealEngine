# Rendering a frame

The runtime and editor use the same Direct3D 12 deferred renderer. In the
standalone sample, press **F1** and open **Render → Pass Map** to see which
passes ran, why others were skipped, and which textures they produced.

## Shader sources

Use paths relative to [engine/shaders](../engine/shaders/) with forward
slashes. A pipeline requests `lighting/direct/deferred_lighting` and DXC
loads `lighting/direct/deferred_lighting.hlsl`. Includes use the same root
and retain their extension, even inside another include.

| Directory | Contents |
| --- | --- |
| `common/` | Shared math, sampling, transforms and screen-space utilities |
| `geometry/`, `terrain/`, `foliage/` | Mesh processing, culling, depth and G-buffer outputs |
| `lighting/` | Shared lighting models, sky, direct light, shadows, ambient occlusion, diffuse, specular and denoising |
| `lighting/indirect/` | Ray generation, hit shading and caches shared by diffuse and specular |
| `raytracing/` | Ray data, sorting, compaction, BVH construction and traversal |
| `translucency/`, `postprocess/` | Blending, exposure, anti-aliasing and final output |
| `ui/`, `editor/`, `debug/` | UI, viewport grid and previews |
| `xegtao/` | Vendored headers and license |

When moving a shader, update its pipeline requests, includes and both
the engine and Showcase solution folders. Deploy preserves subdirectories
and excludes the editor grid and debug previews in
[applicationdeploy.targets](../engine/applicationdeploy.targets).
ImGui and RmlUi share the [textured UI shader](../engine/shaders/ui/textured.hlsl).
For hot reload, edit the active source tree. A staged shaders directory
next to the executable takes precedence over the development checkout.

### Shared shader code

The [shared headers](../engine/shaders/shared/) define data read by both C++ and HLSL.
Keep fields and bit packing in one declaration. Use the C++ branch for type aliases
and layout assertions. For constant buffers, map contiguous CPU arrays to HLSL
vectors with a 16-byte stride. Check offsets with DXC reflection when editing a layout.
Debug and Release capture the shared headers when the shader compiler starts.
Lazy pipelines use those same definitions. A modified shared header blocks the
whole reload before compilation and keeps pending shader edits available. Restore the file
and retry, or rebuild the C++ targets and restart to apply a contract change.
Run the [shared header check](../engine/tests/render/README.md#shared-shader-headers)
after changing these layouts.

| Shared layout | Consumers |
| --- | --- |
| `geometry`, `material`, `culling` | Mesh transforms, GBuffer, indirect draws, motion history, LOD and GPU culling |
| `lighting`, `point_light`, `shadows` | Direct lighting, point light sorting and culling, CSM and GI sun visibility |
| `diffuse`, `gi_lighting`, `pixel_gi` | Sky, SSGI, screen tracing, ray generation, hit lighting and resolve |
| `postprocess` | Histogram, exposure, TAA, FXAA and tone mapping |

Keep entry points in HLSL files and include reusable functions through HLSLI
headers. The pipeline descriptor determines the active bindings for each
variant. The [hit lighting entry point](../engine/shaders/lighting/indirect/hit_lighting.hlsl)
declares these bindings before selecting primary or bounce shading. Both
[wide traversal kernels](../engine/shaders/raytracing/traversal/) bind their
own stack UAV and select a local capacity before including the shared stack.
When changing these headers, exercise both closest-hit and any-hit queries.

## From the scene to the screen

1. `Engine::frame` obtains the swap-chain back buffer. A game frame targets
   that buffer directly. A visible editor viewport calls `renderViewport`,
   which applies the viewport settings and calls the same `render` function
   with a texture target.
   [EditorRendering](../engine/source/render/source/passes/geometry/editorrendering.cpp)
   scopes selection, isolation and placement previews to that viewport call.
   Picking exports an ID target after the G-buffer and reads one pixel after submission.
   The world grid uses scene depth after lighting and before translucency.
   Deploy excludes the editor rendering implementation.
   [RenderView](../engine/source/render/source/renderview.cpp) copies the camera
   and supplies the previous view-projection matrix to the scene. A change in
   jitter mode resets motion history. The renderer samples TAA jitter after
   scene preparation so a history reset restarts the sample sequence. Only
   the frame copy receives the offset. After submission, the view retains
   the jittered matrix for the next frame.
2. [RenderScene](../engine/source/render/source/renderscene.cpp) prepares the
   mesh and environment caches. Transform-only changes update existing draws.
   Scene and layout changes rebuild the list. Terrain and foliage draws follow
   the cached opaque range and are removed after frame submission.
   [FrameContext](../engine/source/render/source/framecontext.hpp) borrows
   the prepared scene, view, settings and shared resources for one frame.
   Geometry and lighting read the same context. Their results stay separate
   and remain available through Pass Map recording.
   [Geometry](../engine/source/render/source/passes/geometry/geometry.cpp)
   selects LODs, prepares sorted indirect draws, and runs the depth prepass
   and G-buffer. When both passes run, optional Hi-Z culling filters the
   frustum result against a farthest-depth pyramid. If filtering fails,
   the frustum result remains available. Terrain and foliage use direct draws.
3. [Lighting](../engine/source/render/source/passes/lighting/lighting.cpp)
   selects the active lighting paths, prepares shadows and visibility, then
   shades opaque pixels into an `RGBA16_FLOAT` HDR target. It resolves
   indirect diffuse lighting, draws the sky, and composites reflections.
   Some ray and screen-space traces start ahead of deferred lighting.
   The lighting result exposes HDR color, shadow bindings for translucent
   draws, and the textures selected for postprocessing and Pass Map.
   Per-frame ray data stays inside the lighting subsystem.
4. Forward translucency blends sorted draws into the HDR scene color.
   Postprocessing leaves the back buffer in `kPresent` or the viewport
   texture in `kShaderResource` for UI composition.
5. The renderer executes pending direct command lists and passes the returned
   fence value to the consumers that track frame submissions. The engine
   draws applicable overlays and UI before calling `present()`.

Follow the calls in [Engine::frame](../engine/source/engine/source/engine.cpp)
and [DeferredRenderer::render](../engine/source/render/source/deferredrenderer.cpp).
After scene preparation, `DeferredRenderer::recordFrame` builds a single
[FrameGraph](../engine/source/render/source/rendergraph/framegraph.hpp)
for the viewport or back buffer. Pass Map records diagnostics at the end of
the graph in development builds. Scene loading, UI and presentation stay outside it.

## Frame graph

[RenderGraph](../engine/source/render/source/rendergraph/rendergraph.hpp)
keeps surviving nodes in dependency order. A read consumes the latest write.
Declare both accesses for blending or a partial update. A write alone allows
the compiler to drop an earlier overwrite. Imported outputs and side effects
such as picking keep the work that produces them alive.

- `addPass` supplies a direct command list and applies declared entry states.
- `addGroup` schedules CPU work. It cannot append passes while recording,
  request entry or exit transitions or write unbound transient slots.
- `createValue` carries CPU results such as a draw list or a selected output.
- `FrameRecording` is passed explicitly to the graph and picking pass. Before any frame
  attachment allocation or command recording, `executeFrame` walks the root
  declarations backwards from imported writes, explicit outputs and side
  effects. Reads preserve the preceding writer. Only an unconditional complete overwrite kills
  the previous version. A skipped conditional write preserves its prior producer. Ordering constraints alone do not keep producers alive.
- Only surviving passes contribute lifetimes and physical slots. Only live
  groups run their CPU callbacks. Declare dependencies between groups on the
  parent graph, including values selected dynamically by a producer. Observed
  bindings enrich Pass Map diagnostics and do not affect liveness.
- GPU mesh culling, both depth pyramids, indirect draw arguments, shadows,
  the tile mask and light sort, deferred MRTs, screen reflections, temporal AA,
  metering, picking and preview are declared on the frame before compilation.
  Each frame has one build ID, one schedule and one pair of physical slot tables.
- GI, AO and their fallback paths are declared before compilation. A runtime
  guard can skip recording a pass when its inputs are unavailable or a preferred
  path succeeded. Guards do not edit the schedule or change allocation. For
  example, XeGTAO plans spatial scratch even if NRD ultimately succeeds. The
  resolve consumes the NRD result or the predeclared spatial fallback.
- RenderGraphContext tracks attachments, SRV/UAV tables, readback and indirect
  arguments at bind time, including multi-dispatch passes. Declare explicit
  exit states with `builder.finish`. Native extensions report their boundary
  bindings and retain responsibility for their internal scratch resources.
  D3D12 reconciles entry states in final submission order. CPU readback of
  editor picking IDs runs after the frame fence has been recorded.

Depth, G-buffer attachments and HDR are logical frame textures. The graph
binds their borrowed pointers in `FrameResources` after successful allocation.
AO, reflection targets, depth pyramids, exposure
histograms, mesh culling outputs and light tile masks are allocated as needed.
TAA and exposure import their previous and next histories. Pass Map's **Render
Graph** tab shows the surviving node order and culled pass and group count, declared accesses, producers, use
intervals and physical IDs, including branches selected while recording.
The tab separates compile-time culling from skipped guards. CPU durations cover
declaration, compilation, physical binding and recording (including diagnostics).
Transient savings compare the sum of live logical DEFAULT resource sizes to
unique physical slots. They exclude imports, CPU-visible buffers, unused pool
capacity and heap fragmentation. Memory in the resource table reflects live
allocations. Repeated IDs should only be counted once.

### Barrier plan and validation

Compilation tracks each physical slot in execution order.
The first use requests a state from the backend. A matching next use can reuse
a confirmed state, even when a new logical handle takes over a slot. Unspecified
accesses and runtime guards break this chain. The backend batches the remaining
transitions and resolves queue entry states. A pass marked `singleDispatch()`
can defer UAV ordering to a subsequent unconditional use. A transition away
from UAV supplies that ordering, while consecutive UAV uses require a barrier.
Multi-dispatch passes keep their internal UAV synchronization.

A context resolves only handles declared by the current pass. When frame
diagnostics are enabled, observed bindings of graph resources are checked
against the pass declaration and the physical lifetime before the inspector
adds extra edges. Access issues identify the pass, resource and reason. Native
SDK internals and immutable materials remain outside this check.

Shadows use the frame graph directly. The draw-command cache feeds receiver classification,
caster culling, directional atlas rendering, shadow resolve and point-light
cube maps. The graph allocates the receiver mask, indirect arguments, atlas,
visibility and cube maps. Atlas and visibility previews survive lighting.
The pass retains the draw cache and fence-protected CPU uploads.

GI derives the trace layout from frame dimensions, lights and quality settings.
SSGI separates tracing, filtering and composition. Diffuse sky separates
primary generation, intersection, misses and denoising. Pixel tracing schedules
primary batches, individual bounces, visibility, shading, filtering, resolve
and optional composition. Paired primary and shadow batches share logical
buffer handles up to the last declared consumer. Compatible scratch slots
can then be reused. Temporal history, acceleration structures, lighting caches
and denoiser internals retain their cross-frame owners.

All graphs record on the same direct queue. Ordered pools can reuse GPU-only
slots across consecutive submissions without waiting on the CPU. CPU-visible
buffers still require fence completion. The final frame fence protects
in-flight allocations across frames and viewport resizes.

### Frame graph validation

Release D3D12 offscreen validation on an RTX 3070 Ti Laptop GPU covered
32 checks per scene, including resize, pass toggles, debug outputs, history
changes and fallback paths. Repeated the Sponza to Cornell Box to Sponza
transition on a single renderer. No graph access issues or D3D12 validation
messages were reported. All tracked allocations were released at teardown.
The largest change in mean green channel versus the previous graph was
0.039 on a 0–255 scale. This check can miss localized visual changes.

| Scene | Median compile (ms) | Logical / physical at 1080p | Reused capacity (MiB) |
| --- | ---: | ---: | ---: |
| Intel Sponza | 0.0207 | 56 / 49 | 168.44 |
| Cornell Box spheres | 0.0155 | 41 / 37 | 110.88 |
| Many lights | 0.0243 | 142 / 137 | 110.94 |
| PBR materials | 0.0175 | 52 / 46 | 160.50 |

Medians include all 32 sampled configurations at 960 and 1920 pixels wide.
Capacity uses the initial 1920×1080 FXAA configuration. Keep compiling each
frame until measured costs justify caching layouts across changes to imports,
histories and pass options. The resource manager smoke test also exercises
dead producers, guard skips, UAV ordering, invalid bindings and RGB readback
when three logical textures reuse two physical allocations.

For preview regression checks, use Intel Sponza and Many Lights. Select
point shadow depth, specular IBL, specular response, temporal color,
automatic exposure, tone-mapped color, raw SSGI and SSGI source. Enable the
corresponding producer for each check. Use TAA for temporal color and FXAA
for the intermediate tone-mapped color. Inspect the Render Graph tab for
access issues, including on the first frame after switching. A preview
without an available producer leaves the output unchanged.

## Pass lifecycle

[DeferredPasses](../engine/source/render/source/deferredpasses.cpp) groups the
passes used by the deferred renderer. Add each new top-level pass to
`DeferredPasses::forEach` once. Top-level passes forward notifications to
their active children, including the current AO implementation.

Implement only the hooks a pass needs. The compiler checks for each call
when instantiating the visitor.

- `resize(width, height, targets)` stages textures in the same
  [resize transaction](gpu-resources.md#resize-and-shutdown) as the shared
  [frame resources](../engine/source/render/source/frameresources.hpp).
  Only the renderer commits the transaction.
- `invalidateHistory()` resets motion-dependent data. Postprocessing resets
  TAA separately so exposure survives a motion reset.
- `recordSubmission(fence)` receives the direct queue fence even for passes
  skipped this frame. Track actual buffer use before advancing a ring slot.
  Lighting forwards this notification to indirect diffuse even when
  the main lighting draw is skipped.

The renderer schedules draws explicitly. Visiting a pass never runs its
draw or dispatch commands.

## Depth pyramids

[DepthPyramids](../engine/source/render/source/passes/depthpyramids.cpp) keeps
pipeline state and declares two optional R32_FLOAT mip chains. The transient
pool owns their physical textures. Occlusion culling reduces prepass depth
with max before the G-buffer. Hierarchical SSR and SSGI share one min
reduction after the G-buffer. Linear traces skip that reduction when neither
effect needs it.

## G-buffer contract

The depth target uses `D32_FLOAT` with near depth 0 and far depth 1.
Without a depth prepass, the G-buffer pass clears and writes depth itself.
It clears all seven color targets even when G-buffer drawing is disabled.

| Target | Format | Shader output |
|---|---|---|
| 0 · Base color | `RGBA8_UNORM_SRGB` | RGB combines the texture, vertex color and material factor. Alpha is 1 for covered pixels and 0 after clear. |
| 1 · Shading normal | `RGBA16_FLOAT` | XYZ stores the signed world-space normal. W stores roughness filtered for specular anti-aliasing. |
| 2 · Material | `RG8_UNORM` | R is perceptual roughness. G is metallic. glTF texture channels G and B scale the respective material factors. |
| 3 · Motion | `RG16_FLOAT` | Previous UV minus current UV. Add this vector to the current UV to look up history. |
| 4 · Geometry | `RGBA16_FLOAT` | XY stores the octahedral face normal. Z stores a smooth-surface offset. W is zero. |
| 5 · Emissive | `RGBA16_FLOAT` | RGB stores emission. Alpha stores material occlusion for lit surfaces and −1 for unlit surfaces. |
| 6 · Specular | `RGBA8_UNORM` | RGB stores the specular-glossiness workflow's reflectance at normal incidence. Alpha selects that workflow when positive. |

Check the [format constants](../engine/source/render/source/deferredrenderformats.hpp)
against the [shared MRT layout and encoder](../engine/shaders/geometry/gbuffer.hlsli)
when changing a channel. The [mesh](../engine/shaders/geometry/gbuffer.hlsl)
and [terrain](../engine/shaders/terrain/gbuffer_terrain.hlsl) entry points use the
[same vertex transform](../engine/shaders/geometry/gbuffer_common.hlsli).
Mesh shading computes derivatives before the alpha test. Terrain supplies
a zero surface offset. Each lighting pass reads only the targets it needs
and uses the [material helpers](../engine/shaders/lighting/surface_material.hlsli)
to distinguish explicit reflectance from the metallic workflow.

The [space transforms](../engine/shaders/common/space_transform.hlsli) reconstruct
world position from pixel center, depth and the inverse view-projection matrix.

## Lighting and visibility

The PBR path evaluates a Cook–Torrance BRDF with GGX, Smith masking and
Schlick Fresnel. For metallic-roughness materials, reflectance at normal
incidence interpolates from 0.04 to the base color as metallic increases.
Specular anti-aliasing uses the larger of material roughness and filtered
roughness. Directional shadows use cascades. Point lights can use cube
shadow maps and per-tile light masks. The **Lighting model** menu also offers
Diffuse and Blinn-Phong.

For diffuse image-based lighting (IBL), the renderer can trace sky visibility
with Radeon Rays. When a traced sky texture
is available it already includes visibility. The environment irradiance
fallback can use raster SSAO, compute SSAO or XeGTAO. This explains why an
enabled AO pass can have no consumer in the final view.

See the [BRDF](../engine/shaders/lighting/brdf.hlsli),
[deferred lighting shader](../engine/shaders/lighting/direct/deferred_lighting.hlsl) and
[lighting pass](../engine/source/render/source/passes/lighting/direct/deferredlightingpass.cpp).

## Indirect diffuse and reflections

Open **Render → Passes → Indirect Diffuse** to choose a GI method. Its
**Rays** tab reports per-stage counters for software tracing.

| Method | Where the indirect signal comes from |
|---|---|
| SSGI | Screen-space rays sample lighting from visible surfaces. |
| Software GI | Radeon Rays traces scene geometry from screen pixels. The software light inputs include the sun and the first active point light. |
| SSGI + Software GI | Pixel GI uses screen tracing with a software fallback for the single diffuse bounce with sky bounce enabled. |

The shared Radeon Rays scene uses opaque mesh instances with source
geometry. Alpha-masked meshes and the terrain and foliage draws appended
later to the frame list fall outside this set. Pixel GI can share primary
hits with the Radeon Rays sky pass. Its filter choices include temporal
bilateral filtering, NRD REBLUR and NRD RELAX.

BorealShowcase enables both screen-space reflections (SSR) and software
specular tracing with SSR fallback. In hybrid mode an early SSR hit with
at least 95% confidence can skip a software ray. The composite adjusts the
specular IBL already in the HDR image to account for the available reflection
signal. In **Render → Debug view → Reflection Sources**, red shows the SSR
weight, green the software contribution weight and blue the remaining IBL
weight. **SSR hits** and **Indirect Specular Contribution** isolate the inputs.

See [sample settings](../samples/borealshowcase/data/settings.json),
[GI selection](../engine/source/engine/source/debugmenu.cpp),
[software tracing](../engine/source/render/source/passes/lighting/diffuse/raytracedgi.cpp),
[SSGI composition](../engine/shaders/lighting/diffuse/ssgi_composite.hlsl) and
[reflection composition](../engine/shaders/lighting/specular/ssr_composite.hlsl).

## Render quality

[RenderPassSettings](../engine/include/engine/render/rendersettings.h) groups lighting controls
under `direct`, `shadows`, `ambient_occlusion`, `indirect_diffuse`, `indirect_specular`
and `ray_tracing`. The last group holds shared BVH, scheduling and lighting cache
options. `geometry` controls culling, sorting, depth, G-buffer, sky drawing and
translucency. `postprocess` controls TAA, exposure, tone mapping and FXAA.
`isTaaActive` checks the output view and G-buffer availability for both camera
jitter and temporal resolve.

Configuration files keep their existing flat keys. For example,
`software_gi_pixel_resolution` maps to `passes.indirect_diffuse.resolution`.

Use **Render > Render quality** for a global preset. **Simple** in a pass
window changes its local budget. Depth Prepass and G-buffer share a mesh LOD
budget. Postprocess and FXAA share an edge search budget. **Advanced** exposes individual controls.
Switching views preserves values. **Custom** means the controlled fields
no longer match a [preset](../engine/source/engine/source/renderquality.hpp).

The debug menu stores explicitly selected presets in the project's ImGui layout
under %LOCALAPPDATA%/BorealEngine/DebugMenu. A global selection sets all budgets.
A local selection replaces only its budget. Editing a controlled value removes
that saved preset, so custom values revert to project settings on restart.
Projects without saved presets use their own configuration.

**Reset to Defaults** restores the pass controls and clears its saved preset.
Exposure resets to the current scene's EV. Authored light settings stay intact.
Use **Reset shared tracing** separately for the BVH, scheduling and caches
shared by diffuse and specular tracing.

| Budget | Low | Medium | High |
|---|---|---|---|
| Camera mesh LOD error | 4 px | 2 px | 1 px |
| Directional shadow filter limit | Unfiltered | Up to PCF | Scene filter |
| Software diffuse and specular | Half width and height | Adaptive 2x2 | Full |
| SSGI, rays per pixel | 4 | 8 | 16 |
| Linear SSR, steps | 32 | 64 | 128 |
| XeGTAO | Low | Medium | High |
| Raster or compute SSAO, samples | 8 | 16 | 32 |
| Point shadow filter | Unfiltered | PCF | PCSS |
| FXAA search steps per side | 4 | 6 | 8 |

Pixel GI presets use one ray per receiver and one diffuse bounce. Presets
target the configured methods, including disabled passes. They preserve
enable flags, denoisers, BVH, scene lights, exposure and the selected AA method.
The sun filter limit only reduces filtering for the current render. FXAA steps
have no effect while TAA is active. Mesh LOD error applies to meshes with
generated LODs in both CPU and GPU camera draws.
FidelityFX SSSR controls its own traversal. Compare GPU costs on the Profile tab.

## Postprocessing and inspection

Under [PostprocessSettings](../engine/include/engine/render/rendersettings.h),
`anti_aliasing` controls TAA and FXAA, `exposure` controls EV and metering,
and `tone_mapping.enabled` gates tone mapping, FXAA and automatic metering.
Use `setTaaImplementation()` to switch raster and compute pipelines at runtime.

**Render → Anti-aliasing** offers Off, FXAA and TAA. The
[AntiAliasing subsystem](../engine/source/render/source/passes/postprocess/antialiasing.cpp)
owns both passes and resets temporal history and jitter when TAA is bypassed.
TAA uses depth and
motion to resolve HDR history before exposure. It requires the final view,
G-buffer and postprocessing with FXAA off.

The [Exposure subsystem](../engine/source/render/source/passes/postprocess/exposure.cpp)
uses manual EV by default. With automatic metering enabled, manual EV acts as
compensation. Debug views pause metering and lighting views use manual EV.
Resizing preserves adaptation. Disabling metering resets its history. The
[histogram metering](../engine/shaders/postprocess/exposure/exposure_resolve.hlsl) computes a
target EV and adapts toward it over time using separate brightening and
darkening rates. The first valid reading initializes the history. See the
[exposure checks](../agent/tasks/032-auto-exposure.md) for reset and resize
behavior. The output shader maps exposed color with `x / (1 + x)` and
encodes sRGB. FXAA runs after tone mapping.
The **HDR lighting (clipped SDR)** view clamps the HDR signal for display.

Use **Direct Only**, **Diffuse IBL Only** and **Indirect Only** to isolate
lighting. Debug views can change which passes run. Return to **Final** before
comparing timings in **Engine → Profile Stats** or taking a
[GPU capture](gpu-capture-tools.md). The [GPU resource guide](gpu-resources.md)
explains how targets and descriptor tables survive in-flight work.
For the exact pass conditions see the
[postprocess coordinator](../engine/source/render/source/passes/postprocess/postprocesspass.cpp),
[tone mapping pass](../engine/source/render/source/passes/postprocess/tonemappingpass.cpp)
and [output shader](../engine/shaders/postprocess/postprocess.hlsl).

[Pass Map diagnostics](../engine/source/render/source/debug/passmapdiagnostics.cpp)
uses the current frame outputs to report postprocessing stages and their dependencies.
The [resource preview](../engine/source/render/source/debug/passresourcepreview.cpp)
draws the selected texture after postprocessing. Pass Map declares the
selected input before compilation to preserve it through preview. Both are
excluded from Deploy. The Render Graph tab persists alongside Frame and
Postprocess. Its table uses the recorded schedule. The canvas tabs summarize
logical stages. Repeated GPU zones with the same path contribute to one
frame total before smoothing. Freeze shows the latest measured frame.

## Ray-tracing hierarchies

The default Radeon Rays hierarchy is `spatial_shared_wide`. The shared
hierarchy can fall back to a flat build when instancing is unavailable.
The **BVH** tab in the Indirect Diffuse and Indirect Specular windows
exposes hierarchy and memory statistics.

Changing **Ray Tracing BVH** rebuilds the hierarchy and resets denoiser
history. Record the mode and [budget settings](../engine/include/engine/render/raytracing.h)
with each comparison.

| Menu option | `ray_tracing_bvh_mode` | Budget setting |
|---|---|---|
| Flat BVH | `flat` | None |
| Compressed BVH4 | `compressed_bvh4` | `ray_tracing_leaf_triangles` accepts 1, 2, 4 or 8. |
| Compressed Wide BLAS/TLAS | `spatial_shared_wide` | `ray_tracing_cluster_triangles` defaults to 524288. |

Compressed BVH4 converts the binary build into wide nodes and packed
triangle records (40 bytes per triangle, including the primitive ID).
The binary tree remains alive until the build fence completes. Conversion
failure keeps the flat tree as the active hierarchy. The BVH memory panel
reports the active representation, so peak memory during conversion can
exceed the displayed total. A grid that cannot encode conservative bounds
visits all children. Stack overflow falls back to scanning packed triangles.

A separate geometry revision tracks mesh-list rebuilds and transform changes
that affect ray-traceable meshes. With a stable spatial partition, instance
order, geometry buffers, filtered indices, LOD and cluster budget, the
compressed shared path can reuse bottom-level structures (BLAS) and update
the top-level structure (TLAS) for a transform edit. Moving a formerly
static mesh can change the partition and require a full build.

In **Details > Mobility**, mark a mesh actor or an imported model node
**Movable** before its first build to keep its geometry in local BLAS.
The setting applies to the entire subtree. Children retain their own
settings when the parent returns to **Static**. Existing levels default
to **Static**, which still allows movement and automatic promotion.
Changing mobility while rendering invalidates the partition and can cause
a rebuild. Save the level so that the next load prepares movers up front.

Each model entry accepts "mobility" ("static" or "movable") and an optional
"movable_nodes" array of objects with a zero-based "index". In C++ call
StaticMeshActor::setMobility(scene::EMobility::kMovable) for the actor or
pass the model node index as the second argument for a subtree. Flat BVH
and Compressed BVH4 still rebuild on transform changes.

See the [settings loader](../engine/source/engine/source/settings.cpp),
[renderer defaults](../engine/include/engine/render/rendersettings.h) and
[ray-scene preparation](../engine/source/render/source/raytracing/raytracingscene.cpp).
