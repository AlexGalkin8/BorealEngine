# BorealEngine roadmap

## Current rendering priorities

1. **Polish regression completed.** The [project and pass checks](tasks/083-engine-release.md#project-and-pass-polish)
   cover scene and lighting changes, resize, Editor and packaged Showcase. Repeat on the release candidate.
2. **[DXR backend](tasks/096-dxr-backend.md) integrated.** Auto is the default for v0.1.0.
   It tries DXR first and falls back to Radeon Rays when initialization fails.
   GPU checks passed for builds, updates, unambiguous inline queries and the Showcase scene route.
   The [BRDF comparison](tasks/096-dxr-backend.md#brdf-gpu-validation) reduced the DXR median
   from 34.24 to 33.77 ms on Intel Sponza. Radeon Rays took 86.13 ms. These are offscreen results.
   Three of four Full views still exceed 33.33 ms. The [motion checks](tasks/096-dxr-backend.md#motion-and-validation)
   updated Sponza and Village without a full rebuild. [Auto fallback](tasks/096-dxr-backend.md#startup-failure-diagnostics)
   passed three injected startup failures on the RTX and the unsupported-device check on Iris Xe.
   [Stable bounce sampling](tasks/096-dxr-backend.md#stable-bounce-sampling) cut the largest
   regional HDR difference between backends from 3.09% to 0.51%.
   The [isolated ceiling and transition checks](tasks/096-dxr-backend.md#isolated-ceiling-light)
   passed on both backends. The [Windows preview](tasks/083-windows-validation.md) opened,
   saved and reopened a project. Repeat with the approved release binaries.
3. **In validation — stabilize fullscreen 1080p at 30 FPS before release.**
   [Nine uncapped runs](research/software-tracing-budget/release-pacing.md) passed on the laptop.
   All three capped scenes averaged 30.00 FPS.
   The [keyboard check](research/software-tracing-budget/release-pacing.md#fullscreen-with-keyboard-input)
   recorded 3,806 displayed intervals with no drops and a 42.05 ms maximum.
   The [Medium button with Auto](research/software-tracing-budget/release-pacing.md#auto-and-the-medium-button)
   delivered 30.0017 FPS on the DXR laptop, with two intervals over 40 ms and no drops.
   [Live input and scene transitions](tasks/083-windows-validation.md#debug-startup-and-input)
   passed on the laptop. The [preset comparison](research/software-tracing-budget/presets.md)
   led to two interactions at Quarter with PCF for Low and Half for Medium. The
   [silhouette check](research/software-tracing-budget/presets.md#missing-reflection-samples)
   reduced bright outliers in the goal profile from 2,834 to 410. The [longer balcony check](research/software-tracing-budget/presets.md#balcony-history-after-motion)
   separated transient error from a roughly 5% wall difference. Retain the current sampling
   after the [matched Medium check](research/software-tracing-budget/presets.md#matched-medium-and-full-on-the-balcony). Recheck
   [image quality](tasks/095-graphics-presets.md), display intervals and the target
   hardware for the [release milestone](tasks/094-30-fps.md).
   The longer-term target remains 60 FPS.
4. **Ship the first stable release, v0.1.0.** Complete regression, packaging and distribution
   checks on the release candidate with both tracing paths.
5. **After release — ReSTIR GI and Neural Radiance Cache.** Compare [resampling](tasks/040-cornell-gi-comparison.md#restir-gi-plan)
   and [radiance caching](tasks/051-neural-radiance-cache.md) separately against the released DXR
   baseline before evaluating them together.

## Boreal Engine v0.1.0

Track the release candidate and remaining checks in [task 083](tasks/083-engine-release.md).

- [x] Run the initial [project and pass regression](tasks/083-engine-release.md#project-and-pass-polish).
- [ ] Complete [software tracing validation](tasks/094-30-fps.md) and repeat the checks on the release candidate.
- [x] Check [DXR, explicit software and Auto fallback](tasks/083-windows-validation.md#backend-selection-and-quality-checks) on the laptop.
- [ ] Repeat the [DXR backend](tasks/096-dxr-backend.md) and software checks with the release revision on target hardware.
- [x] Establish RAII ownership, separate frame stages in DeferredRenderer and
  complete the [GPU resource lifetime audit](../docs/gpu-resources.md#resource-lifetime-audit-2026-12-22).
- [x] Introduce a transient resource pool and build the [Render Graph](../docs/rendering.md#frame-graph).
- [x] Migrate the direct-queue passes and [check frame outputs](../docs/rendering.md#frame-graph-validation) across scene changes and resize.
- [x] Implement [frame threading and queue scheduling](tasks/088-render-thread.md), including the optional GPU Submission Thread.
- [x] [Compare recording, submission and overlap](research/software-tracing-budget/queues.md). Keep inline submission, up to four graph lists, automatic geometry splitting and Direct.
- [x] Refresh [Debug Menu, Render Graph and GPU diagnostics](../docs/tools.md#frame-inspection) for the resulting execution model.
- [x] Design the Boreal Engine logo and prepare application icons for v0.1.0.
- [x] Define the engine version and generate build metadata in core.
- [x] Expose build metadata in Windows resources, startup logs and Tracy.
- [x] Show version and build details in Debug Menu and Editor.
- [x] [Audit persisted formats](../docs/file-formats.md) and version projects and scenes.
- [x] Add the CPU-side asset module with source GUIDs, product IDs and [metadata files](../docs/file-formats.md#asset-metadata).
- [x] Index source files in an Asset Registry and report duplicate GUIDs and missing references.
- [x] Connect asset handles, importers, dependencies and derived data to scene loading and Deploy.
- [x] Add a basic [Asset Browser](../docs/assets.md) and test path-based scene migration on a Cornell Box copy.
- [x] Verify Asset Browser filtering, refresh, placement, save and reopening after relocation on a Cornell Box copy.
- [x] Embed imported hierarchies in scene schema 3 and support independent mesh placement, save, reload and selective Deploy.
- [x] Independently review the asset system and fix registry, reference persistence, cache and Deploy issues.
- [x] Validate prepared texture and LOD payloads and serialize publication of identical cache keys.
- [x] Protect incompatible [terrain checkpoints](../docs/file-formats.md#player-checkpoints) and newer terrain schemas from overwrite.
- [x] Verify BBTS v1, project and scene compatibility and recovery of BC, LOD, DXIL and PSO caches.
- [x] Automate [Radeon Rays preparation and staging](../docs/build.md#optional-ray-tracing-and-denoising) and verify a clean Showcase Release x64 build.
- [x] Cook standalone [2D Texture Assets](../docs/cooked-assets.md) and verify all mip levels through D3D12 readback.
- [x] Write `.btex` textures with per-mip LZ4 and Zstd compression and optional editor metadata. Read legacy `.basset` v1 and v2.
- [x] Cook LOD0 primitives as `.bmesh`, resolve by product ID and verify D3D12 vertex and index readback.
- [x] [Export and verify project and scene fixtures](../docs/file-formats.md) with the development writer.
- [x] [Package and launch separate Editor and Showcase previews](tasks/083-windows-validation.md).
- [x] Include MIT for original code and shaders and [use Boreal studio lighting in the stock archive](tasks/083-windows-validation.md#environment-provenance).
- [ ] Review final notices and redistribution terms for the files being published.
- [ ] Freeze final project and scene files from the release candidate.
- [ ] Verify clean builds, scene regressions and packaged startup.
- [ ] Publish v0.1.0 with a Git tag, changelog and Editor and Showcase archives.

## Asset follow-up after v0.1.0

- [x] Cook [materials](../docs/cooked-assets.md#cook-a-material-library) as `.bmat` and resolve embedded and external texture views by asset ID.
- [x] Cook [static mesh scenes](../docs/cooked-assets.md#cook-and-load-a-scene) and load all dependencies by GUID without source files.
- [x] Integrate GUID-based static scene cooking into [Deploy](../docs/build.md#select-levels) and validate staged selections before publication.
- [x] Extend binary scene cooking to terrain and foliage.
- [x] Share editable .bscene levels between Editor and runtime and package referenced products without source reimport.
- [x] Add source texture thumbnails and on-demand model vertex previews in the Asset Browser.
- [x] Package GUID-based levels into [Deploy archives](../docs/cooked-assets.md#deploy-archives) without model sources or editor metadata.
- [ ] Audit the final distribution for shader sources, including runtime Radeon Rays kernels.
- [x] Add optional Deploy encryption for the archive index and independently
  readable data blocks after compression. Evaluate AES-256-GCM with a unique
  nonce per key and block, including across builds. Authenticate block identity
  and verify each block before decompression.
- [x] Define build and runtime key provisioning and rotation. Keep keys out of
  source control, logs and package manifests. Document client-side protection limits.
- [x] Smoke-test Showcase startup from isolated encrypted and plain packages without model sources.
  Compare all product bytes, test random reads and reject incorrect or missing keys and damaged records.
- [x] [Check both packaged scenes, browser previews and all material mips](tasks/083-windows-validation.md#archives) against the loose products.
- [ ] Asset hot reload and streaming.
- [ ] Material authoring and a graphical dependency viewer.
- [ ] Evaluate a shared derived data cache for team builds.

## Debug Menu follow-up

- [ ] Expose per-pass denoiser settings in Advanced. Start with Direct Sky RELAX
  controls for AntiFirefly, diffuse prepass radius, accumulation frames and
  à-trous iterations. Support restoring defaults and resetting the affected
  history so that comparisons use the new settings.

## Current implementation snapshot

This table compares the source at `1204218` with the
[original milestone plan](#historical-milestone-plan). See [current state](../docs/current-state.md)
for evidence and verification limits and the [documentation index](../docs/README.md)
for workflows. Earlier task reports cover the revisions they tested.

| Stage | Implemented at `1204218` | Evidence and remaining checks |
|---|---|---|
| M0. Stable baseline | The engine, editor and game projects define x64 Debug and Release configurations. | Repeat [builds](../docs/build.md), textured sample startup, [resize](tasks/005-window-resize.md) and D3D12 diagnostics for the revision under test. |
| M1. Static models and materials | Assimp imports static models by default. TinyGLTF remains available for glTF and GLB. | Verify transforms, winding, normals, tangents and geometry sharing on a known fixture for each import path. |
| M2. Depth and G-buffer | The optional depth prepass feeds a [seven-target G-buffer](../docs/rendering.md#g-buffer-contract). | [007](tasks/007-depth-prepass.md) and [011](tasks/011-gbuffer-pass.md) cover the original passes. Check the current attachments and depth across resize in a new capture. |
| M3. Deferred lighting | [Deferred PBR](../docs/rendering.md#lighting-and-visibility) includes directional and point lighting, shadows and indirect lighting options. | [012](tasks/012-deferred-directional-lighting.md) covers directional lighting. Compare the current modes at a fixed camera and exposure. |
| M4. Postprocessing | The renderer supports manual and metered exposure, temporal adaptation, tone mapping and SDR output. | See [postprocessing](tasks/016-postprocess-and-debug-views.md) and [eye adaptation](tasks/032-auto-exposure.md). Check reference pixels, exposure transitions and resize together. |
| M5. Minimal editor | The [editor](../docs/editor.md) supports project creation, object editing, level persistence, Play and packaging. | Reopen an edited level after restart and compare transforms and assets. See [editor development](#editor-development) for gaps in undo and recovery. |
| M6. Integrated demo | [Showcase](../docs/running-showcase.md), [level transitions](../docs/level-transitions.md) and [Deploy packaging](tasks/037-deploy-build.md) are available. | The integrated performance run remains open. Capture an editor-authored level and record frame times and limitations using the measurement criteria below. |
| M7. Terrain extension | [BorealTerrain](../samples/borealterrain/README.md) supports heightfield editing, cover painting, runtime deformation and checkpoints. | [033](tasks/033-heightmap-terrain.md) covers 64 m and 128 m terrain. Check a reference slope and measure GPU cost before extending culling or LOD. |

**Uncommitted changes** include [ray-tracing hierarchy selection and diagnostics](../docs/rendering.md#uncommitted-ray-tracing-changes).
The local [editor roadmap](EditorRoadmap.md) and [LedGiShow task](tasks/052-led-gi-showcase-scene.md)
are uncommitted plans. The [backlog](tasks/Backlog.md) tracks priorities, and
the [technology roadmap](TechnologyRoadmap.md) lists research candidates.

## Editor development

- [x] [Persistent IDs](tasks/055-editor-object-identity.md) for mesh placements, point lights and area lights in binary scenes.
- [x] [Scene transform groups](../docs/editor.md#build-a-lamp-with-transform-groups) with mesh and point light children, local/world editing and binary persistence.
- [x] [Mesh and light components](../docs/scenes.md#light-components) with local offsets, world snapshots and editor controls. Area light rendering remains pending.
- [x] [Reusable .bmodel assets](../docs/editor.md#save-and-place-a-reusable-model) with assembled previews and editable copies across levels.
- [ ] [Linked model instances](tasks/073-editor-prefabs.md), sparse overrides, conflict handling and packaging.

The [editor roadmap](EditorRoadmap.md) tracks the work following the M5
baseline. Project and level management, viewport picking, transform gizmos,
partial undo, terrain tools, Play and packaging are available in the sources.
The current plan separates authoring reliability from rendering experiments
so each can progress independently.

| Priority | Outcome | First checks |
|---|---|---|
| P0 · E1–E4 | Reliable editing, recovery, object identity, portable assets and per-instance materials | [Undo an exposure change](tasks/053-editor-edit-history.md), [repair a missing model](tasks/057-editor-asset-validation.md) and [edit one material instance](tasks/059-editor-materials.md). |
| P1 · E5–E8 | Shared render diagnostics, repeatable measurements and level design tools | Combine [render presets](tasks/061-editor-render-settings.md) and [fixed views](tasks/063-editor-camera-bookmarks.md) for a [Cornell Box comparison](tasks/064-editor-render-comparison.md). Extend placement and terrain editing. |
| P2 · E4, E9–E10 | Asset viewers, animation, reusable content and project tools | Start [Sequencer Lite](tasks/070-editor-sequencer.md) when [LedGiShow](tasks/052-led-gi-showcase-scene.md) needs repeatable motion. Keep the remaining tools independently scheduled. |

## Natural environments (M7)

Extend the current terrain and foliage paths with [shared wind (084)](tasks/084-shared-wind.md)
and the [environment backlog](tasks/Backlog.md#natural-environments-and-weather).
Develop the supporting [E8 authoring tools](EditorRoadmap.md#environment-and-vegetation-authoring-e8)
in parallel, starting with Environment Assets, Foliage Editor and Vegetation
Assets, then weather maps and biome distribution.
Apply the same wind to grass, trees, particles and clouds as their systems
become available. Use the measured outdoor baseline to schedule
[scalable animated vegetation (085)](tasks/085-scalable-vegetation.md),
including animation LOD, procedural generation and conditional forest RT research.

## Historical milestone plan

The 2026-11-22 plan used `73f912a` and the task reports available then.
The milestones follow the accepted [deferred pipeline](decisions/001-deferred-pipeline.md)
and [ImGui editor](decisions/002-imgui-editor.md) decisions. The status labels
and sequence below describe the original proposal at that revision.

| Stage | Scope and exit criteria | Status on 2026-11-22 |
|---|---|---|
| M0. Stable baseline | Build Debug and Release, run the textured sample, verify resize and check debug-layer output. | Build, texturing and shutdown evidence in tasks 002–004. Resize smoke checks in 005 and later rendering tasks. |
| M1. Static models and materials | Verify import transforms and winding on a small fixture; check normals, tangents and shared geometry across instances. | glTF base color and normal maps exercised. Broader import and instance checks remain proposed. |
| M2. Depth and G-buffer | Opaque depth prepass and two MRTs agree across frames and resize. Verify capture, readback and normal-map behavior. | Opaque scope implemented and verified in [007](tasks/007-depth-prepass.md) and [011](tasks/011-gbuffer-pass.md); RenderDoc available via [009](tasks/009-renderdoc-launch.md). |
| M3. Deferred lighting | Approve the format and color-space contract, then run [012](tasks/012-deferred-directional-lighting.md). One directional diffuse light produces predictable linear HDR values and a visible SDR preview. | Proposed next rendering milestone. |
| M4. Postprocessing | Consume M3 HDR, apply exposure and tone mapping, and encode SDR once. Verify reference pixels and resize. | Proposed. Depends on M3. |
| M5. Minimal editor | Embed the scene in an ImGui viewport. List, select, add, remove and transform objects. Save and restore a versioned level after restart. | Proposed. The debug UI and editor data model can start in parallel with M3–M4. Final viewport integration uses the M4 output. |
| M6. Integrated demo | Render an editor-authored level through the full pipeline. Record reference captures, known limitations and steady-state frame times. | Proposed. Depends on M3–M5. |
| M7. Terrain extension | First validate a [small heightmap level](tasks/033-heightmap-terrain.md) through the same depth, G-buffer and lighting passes. Test large-world features as a separate increment. | Candidate after M6. Terrain design remains open. |

## Historical sequence and decisions

1. **Next.** Write down the contract for albedo, normal, depth, HDR and back-buffer
   formats and color spaces. Implement and capture task 012. Use the existing
   normal and albedo SRVs. Add depth sampling with the first position-dependent
   effect, followed by point lights. Evaluate ambient, spot lights and PBR as
   separate increments.
2. **Parallel.** Check ImGui descriptor lifetime and input routing. Build the
   debug shell over the current output and render the UI after scene color
   conversion. Decide stable actor IDs, level schema and the editor/runtime
   boundary before save/load. Decide ID-buffer picking and gizmo scope before
   those features start.
3. **Measure.** Start with a fixed scene and camera in M3. At M6 record hardware,
   resolution, quality and presentation settings, median and 95th-percentile
   frame times, and GPU time by pass. The target is 1920×1080 at 60 FPS
   (16.67 ms per frame) on RTX 3060, i7-8700K and 16 GB RAM.
4. **Extend.** Choose image-quality and performance work from the backlog based
   on reference images and measurements. Decide terrain data, materials, LOD
   and level integration in M7; use small-level evidence to decide tiling,
   coordinate precision and streaming.

The project author writes the shaders with agent assistance. Record pass inputs,
outputs, formats, coordinate spaces and verification cases before shader work.
Update milestone status with task links and evidence.
