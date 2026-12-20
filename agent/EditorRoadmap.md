# Boreal Editor roadmap

This plan extends [M5](Roadmap.md#editor-development) under the accepted
[Dear ImGui editor decision](decisions/002-imgui-editor.md). The E1–E10 labels
below describe the current stages. Use the numbered tasks for handoffs across
chats. Earlier planning drafts used different E labels.

## Starting point

Source review of the working tree based on `1204218`. Runtime verification
belongs to the individual tasks. See the [editor guide](../docs/editor.md)
for the basic workflow.

| Area | Available today | Remaining limitation |
|---|---|---|
| Projects and levels | [Project browser](../editor/source/projectbrowser.cpp), project generation, level switching, save prompts, Play and packaging | The Play host uses sample-specific callbacks. A missing model can prevent opening the level. |
| Editing | [Outliner and viewport](../editor/source/editorworkspace.cpp), folders, imported nodes, search, picking, isolation, transform gizmos, translation snap and edit history | Selection is singular. Some light, exposure, fog and folder changes bypass undo. |
| Content | [Level storage](../editor/source/levelstorage.cpp) retains instance transforms and node overrides. Import supports GLB, glTF, OBJ and FBX. | External paths can be machine-specific. [Selected-level staging](../engine/deploy/stage_scene.ps1) supports GLB, glTF and OBJ. Mesh material overrides need an authoring path. |
| Rendering | [Viewport debug views](../engine/include/engine/render/renderer.h), light and camera guides, shadow coverage and [shader hot reload](../docs/tools.md#shader-hot-reload) | Full [pass controls and profiling](../engine/source/engine/source/debugmenu.cpp) live in the standalone host. Area lights and fog have saved properties with rendering pending. |
| Terrain | [033](tasks/033-heightmap-terrain.md) provides terrain authoring. [039](tasks/039-level-population-tools.md) provides terrain placement and a grass brush. | Cover assignment, placement on meshes, multiple layers and road authoring remain open. |

## What to start next

**First edit.** Reproduce the move → exposure → undo case in [053](tasks/053-editor-edit-history.md).
Make the first undo restore only exposure and the second return to the saved
model transform. Reuse the command pattern for new property editors.

**First rendering experiment.** Inspect an existing model's material slots in
[059](tasks/059-editor-materials.md) while [061](tasks/061-editor-render-settings.md) exposes GI and reflection controls and [063](tasks/063-editor-camera-bookmarks.md)
locks the camera and render size. Use those presets and bookmarks for a
static Cornell Box comparison in [064](tasks/064-editor-render-comparison.md). This can start before the asset
browser, group editing or animation work is complete.

**First content check.** In parallel, run [057](tasks/057-editor-asset-validation.md) against a disposable project
with a broken model link. Restore it before opening the level, then exercise
the same dependency checks before packaging.

## Stages and priorities

P0 covers safe editing and the core content workflow. P1 covers rendering
research and level production. P2 covers extensions that can wait for a
specific use case. Stages group related work. Only the dependencies in the
tasks constrain the order of implementation.

| Stage | Priority and tasks | Exit check |
|---|---|---|
| E1. Editing foundation | P0 · [053 History](tasks/053-editor-edit-history.md), [054 Save As and recovery](tasks/054-editor-save-recovery.md) | Undo and redo through the saved revision. Restart after interruption and recover the latest complete snapshot. |
| E2. Object manipulation | P0 · [055 IDs and duplication](tasks/055-editor-object-identity.md), [056 Selection and groups](tasks/056-editor-multi-selection.md) | Duplicate, parent, transform and paste a group into another level with valid references and one undo per action. |
| E3. Asset management | P0 · [057 Import and validation](tasks/057-editor-asset-validation.md), [058 Content Browser](tasks/058-editor-content-browser.md) | Move a project, repair references, reimport an edited model and package its dependencies. |
| E4. Material authoring | P0 · [059 Material inspector and instances](tasks/059-editor-materials.md) · P2 · [060 Asset viewers](tasks/060-editor-asset-viewers.md) | Change one panel's emission, reopen the level and verify the second instance still uses its original material. |
| E5. Rendering tools | P1 · [061 Settings and profiling](tasks/061-editor-render-settings.md), [062 Output Log](tasks/062-editor-diagnostics.md) | Match the active rendering path in Showcase and diagnose a shader reload failure from the editor. |
| E6. Rendering research | P1 · [063 Bookmarks](tasks/063-editor-camera-bookmarks.md), [064 Comparison](tasks/064-editor-render-comparison.md), [065 Pixel Inspector](tasks/065-editor-pixel-inspector.md), [066 Debug views](tasks/066-editor-debug-views.md) | Repeat a 1080p comparison, inspect a suspect pixel and export images and timings with their settings. |
| E7. Level design | P1 · [067 Blockout and placement](tasks/067-editor-blockout.md), [068 Light tools](tasks/068-editor-lighting.md) | Build a room from primitives, measure it, place a prop on a table and place lights from the viewport. |
| E8. Environment | P1 · [068 Environment presets](tasks/068-editor-lighting.md), [069 Terrain layers](tasks/069-editor-terrain-layers.md), [039 road splines](tasks/039-level-population-tools.md#3-roads) | Reopen a lit terrain with painted cover, multiple foliage layers and a road across a chunk seam. |
| E9. Animation | P2 · [070 Sequencer](tasks/070-editor-sequencer.md) | Replay the same camera, occluder and emission changes at matching frame indices. |
| E10. Advanced authoring | P2 · [071 Play](tasks/071-editor-play-controls.md), [072 Workspace](tasks/072-editor-workspace.md), [073 Prefabs](tasks/073-editor-prefabs.md), [074 Material graph](tasks/074-editor-material-graph.md), [075 Audit](tasks/075-editor-asset-audit.md), [076 Settings and console](tasks/076-editor-project-settings.md), [038 RmlUi Designer](tasks/038-rmlui-designer.md) | Validate each tool independently on a real project. Keep editor state separate from packaged game data. |

## Dependencies and handoff

- **Editing.** 053 provides the history model for 054 and 055. Use 055 IDs
  for 056, animation targets and prefabs. Preserve legacy levels on load.
  A read-only inspector can ship before persistent material overrides.
- **Content.** 057 supplies dependency resolution for 058 and packaging.
  Resolve node and slot conflicts before reimport. Enable drag-and-drop on
  existing terrain first, then use 067 for indoor placement.
- **Rendering.** Share effective pass settings with Showcase. Keep transient
  inspection separate from level edits, named presets and project defaults.
  Validate the first 064 run against [040](tasks/040-cornell-gi-comparison.md).
  Measure median and p95 frame and GPU pass times in Release without editor
  UI or capture overhead. Record the actual adapter, settings and peak VRAM.
  The [project target](ProjectBrief.md#hardware-and-performance) is 1920 × 1080
  at 60 FPS on RTX 3060. The frame budget is about 16.67 ms.
- **Motion.** Start the Lite portion of 070 when the dynamic
  [LedGiShow benchmark](tasks/052-led-gi-showcase-scene.md) needs reproducible
  motion. Keep the full timeline deferred. Preserve Yothuba's scene credit.
  Check emitted surface color and its contribution to GI independently.
- **Terrain.** The cover picker in 069 can proceed with the existing two
  materials. Keep tests at 64 × 64 m and 128 × 128 m. Use 039 for roads.
  Future water placement, dynamic sky and wind controls follow the
  [natural environment candidates](tasks/Backlog.md#natural-environments-and-weather).
  Larger worlds remain deferred.

For each delivered increment, record the revision, checks, remaining limits
and next step in its task. Update the [task index](tasks/README.md) and
[backlog](tasks/Backlog.md#m5--debug-ui-and-minimal-editor) with evidence.
