# Current state

This snapshot uses commit `1204218` as the baseline. The working tree also
contains the [uncommitted changes](#uncommitted-working-tree) listed below.
See the [documentation index](README.md) for instructions and the
[roadmap](../agent/Roadmap.md) for planned work.

## Implemented

| Area | Available at `1204218` |
|---|---|
| Platform | Windows x64, C++20 and Direct3D 12. [Debug and Release](build.md) include development tools. Deploy builds standalone games. |
| Editor | [Projects and levels](editor.md), C++ project generation, static models and hierarchy, picking, transform gizmos, terrain and foliage tools, undo for supported edits, Play and packaging. |
| Runtime | [Scene loading and reset](level-transitions.md), background import and texture preparation, batched GPU uploads, fence-gated activation and an RmlUi level menu in Showcase. |
| Samples | [Showcase](running-showcase.md) starts in Intel Sponza in development. Its standard Deploy package starts in `motion_vectors`. [Terrain](../samples/borealterrain/README.md) starts in `terrain_test` and supports deformation and checkpoints. |
| Frame | [Deferred PBR](rendering.md), depth prepass, GPU culling and Hi-Z occlusion, directional cascades, tiled point lights and cubemap shadows, forward translucency and HDR postprocessing. |
| Indirect lighting | [Diffuse and specular paths](rendering.md#indirect-diffuse-and-reflections) include SSGI, RSM, SSR and optional Radeon Rays software tracing. NRD denoisers require an installed build. Brixelizer provides diffuse sky visibility in development builds. |
| Exposure and AA | Manual EV by default, optional histogram metering with temporal eye adaptation, motion vectors, TAA and FXAA. |
| Diagnostics | [Pass map, frame inspection, profiler and Tracy](tools.md), [PIX and RenderDoc](gpu-capture-tools.md), GPU counters and [resource checks](../engine/tests/render/README.md). |

## Uncommitted working tree

- **Software tracing.** The [local BVH implementation](rendering.md#uncommitted-ray-tracing-changes)
  adds shared acceleration structures, switches the default from `flat` to
  `spatial_shared_wide`, exposes hierarchy statistics and separates
  traceable geometry changes from other scene updates. The expanded
  [regression checks](../engine/tests/render/README.md) accompany these changes.
- **Build and packaging.** The [runtime target](../engine/applicationruntime.targets)
  stages optional Radeon Rays files in x64 Deploy. The local
  [Assimp build](../scripts/build_assimp.ps1) selects program database debug
  information and the [RmlUi build](../engine/third_party/rmlui/CMakeLists.txt)
  sets a CMake policy minimum when configuring FreeType.
- **Planning.** The [editor roadmap](../agent/EditorRoadmap.md) and
  [LedGiShow proposal](../agent/tasks/052-led-gi-showcase-scene.md) describe
  future work. Their presence in the checkout does not establish feature support.

## Verification and limits

This documentation pass checked source, project files, sample data and Git
diffs. It did not rebuild or run the applications. Existing records cover
specific builds, scenes and hardware.

- [Exposure tests](../agent/tasks/032-auto-exposure.md) measured adaptation
  along a Sponza route and checked history resets and resize.
  [Hi-Z](../agent/tasks/046-hiz-occlusion-culling.md) and
  [reflection experiments](../agent/tasks/047-hybrid-reflections.md) document
  their own comparison conditions.
- The uncommitted [GI experiment log](../agent/tasks/040-cornell-gi-comparison.md)
  records earlier Debug and Release builds of the engine, Showcase and
  Terrain, a Showcase Deploy run and BVH GPU validation on an RTX 3070 Ti
  Laptop GPU. Its transform-edit measurements use a synchronous GPU wait
  and document the first-move rebuild separately from subsequent updates.
  The [project target](../agent/ProjectBrief.md) of 1920 × 1080
  at 60 FPS on an RTX 3060, i7-8700K and 16 GB RAM still needs an integrated
  measurement on the target hardware.
- The [gallery](images/README.md) preserves earlier captures. It cannot
  establish visual parity for the current working tree.

### Known limits

- Static model and material support varies by format. The editor can import
  FBX. [Selected-level packaging](build.md#select-levels) accepts GLB, glTF
  and OBJ.
- Some GPU creation and scene activation work runs on the engine thread.
  A level switch can still interrupt frame pacing.
- The editor persists area lights and fog settings. The renderer has no
  active pass for area lighting, fog, motion blur, depth of field, bloom or
  lens flare. Commit `680e678` removed the unused fog and postprocess stubs.
- The [Brixelizer GI prototype](../agent/tasks/045-brixelizer-gi.md) is
  planned separately from the current sky visibility path. Software rays
  have [geometry and lighting limits](rendering.md#indirect-diffuse-and-reflections).
