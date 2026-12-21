# Rendering a frame

The runtime and editor use the same Direct3D 12 deferred renderer. In the
standalone sample, press **F1** and open **Render → Pass Map** to see which
passes ran, why others were skipped, and which textures they produced.
This guide follows the source at `1204218`. The last section covers
uncommitted changes in the working tree.

## From the scene to the screen

1. `Engine::frame` obtains the swap-chain back buffer. A game frame targets
   that buffer directly. A visible editor viewport calls `renderViewport`,
   which applies the viewport settings and calls the same `render` function
   with a texture target.
   [EditorRendering](../engine/source/render/source/passes/geometry/editorrendering.cpp)
   scopes selection, isolation and placement previews to that viewport call.
   Picking reads one pixel from a lazily allocated ID target after the G-buffer.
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
   and remain available through Pass Map recording and submission.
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
The renderer records the pass map for diagnostics after scheduling the passes.
The C++ calls determine execution order.

## Pass lifecycle

[DeferredPasses](../engine/source/render/source/deferredpasses.cpp) groups the
passes used by the deferred renderer. Add each new top-level pass to
`DeferredPasses::forEach` once. Use the optional branch for passes that may
be unavailable or created on demand. The visitor looks up the current
instance on every notification, including after an AO implementation switch.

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
  Deferred lighting also forwards this notification to diffuse sky tracing
  when the main lighting draw is skipped.

The renderer schedules draws explicitly. Visiting a pass never runs its
draw or dispatch commands.

## Depth pyramids

[DepthPyramids](../engine/source/render/source/passes/depthpyramids.cpp) owns two
lazy R32_FLOAT mip chains. Both use the same copy pipeline. Occlusion culling
reduces prepass depth with max before the G-buffer. Hierarchical SSR and SSGI
share one min reduction after the G-buffer. Linear traces skip that reduction
when neither effect needs it. Each chain tracks its last submission separately
so resizing one waits only for its own previous use.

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
against the [mesh shader](../engine/shaders/gbuffer.hlsl) and
[terrain shader](../engine/shaders/gbuffer_terrain.hlsl) when changing a channel.
The [space transforms](../engine/shaders/space_transform.hlsli) reconstruct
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

See the [BRDF](../engine/shaders/brdf.hlsli),
[deferred lighting shader](../engine/shaders/deferred_lighting.hlsl) and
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
[SSGI composition](../engine/shaders/gi/ssgi_composite.hlsl) and
[reflection composition](../engine/shaders/ssr_composite.hlsl).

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
[histogram metering](../engine/shaders/exposure_resolve.hlsl) computes a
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
and [output shader](../engine/shaders/postprocess.hlsl).

[Pass Map diagnostics](../engine/source/render/source/debug/passmapdiagnostics.cpp)
uses the current frame outputs to report postprocessing stages and their dependencies.
The [resource preview](../engine/source/render/source/debug/passresourcepreview.cpp)
draws the selected texture after postprocessing. Both are excluded from Deploy.

## Uncommitted ray-tracing changes

The working tree changes the default Radeon Rays hierarchy from flat to
`spatial_shared_wide`. The shared hierarchy can fall back to a flat build
when instancing is unavailable. The new **BVH** tab in the Indirect Diffuse
and Indirect Specular windows exposes hierarchy and memory statistics.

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
