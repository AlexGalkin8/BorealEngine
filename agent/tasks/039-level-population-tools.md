# 039. Level population tools

Status: Place Objects and the grass brush are implemented. Roads and water are planned.

## 1. Place Objects

- Add **Tools > Place Objects** with model selection, a placement preview, and click to place. Start with terrain raycasts and reuse the existing model importer, actor transforms, Outliner, gizmo, and edit history. Add mesh surface placement when the picking path can return a world hit.
- Keep trees upright by default and place the authored pivot at the hit point. Use one tree and one rock to validate asset pivots and grounding before adding orientation controls.
- Accept when both assets can be placed on a slope, selected and moved, and each placement can be undone and redone once. Reopen the level and verify the saved transforms and shadows.
- In the editor, choose **Tools > Place Objects**, select a model, then hover or click the terrain in the Final viewport. Each click places an independently editable actor. **Done** or **Esc** returns to the Outliner and gizmo.

## 2. Foliage

- Add a separate **Tools > Foliage** mode with asset selection, paint and erase, radius, density, and scale variation. Start with one grass mesh and use instanced rendering for repeated meshes. Keep terrain cover painting in Terrain Editor and use the grass cover mask to restrict grass placement.
- Accept when a stroke across a chunk seam can be undone once and its resulting placement survives save and reload. Verify that a bare-soil trail stays clear and measure GPU time before expanding density or adding LOD.
- The first implementation stores one grass mesh and its instances per level. The brush reduces density according to terrain cover and applies a single edit on release. Terrain edits resample instance heights and hide instances on fully bare soil. Depth, G-buffer, and directional shadows use indexed instancing.

## 3. Roads

- Use Paint Cover for the first dirt trail. Add a road scene object with editable spline points, width, and terrain projection. Generate a strip mesh and edit its points in the viewport.
- Accept when a curved road crosses a chunk seam without visible gaps or z-fighting and its spline survives save and reload.

## 4. Water

- Add a pond scene object with a bounded surface and an editable water level. Use the existing translucency path for the first material and evaluate shoreline depth blending and reflections on that pond.
- Accept when the pond has a stable shoreline during camera movement and its bounds and level survive save and reload.
- The pond is the first slice of the [realistic water and rivers candidate](Backlog.md#natural-environments-and-weather).

## Verification

- Release headless editor verification placed a test tree and rock on opposite sides of a sloped terrain. A held click produced one actor and one edit. Undo and Redo restored the expected actor count. Save and reload preserved both world positions.
- Release D3D12 readback verified that the preview renders in Final and is excluded from picking, the default Play viewport, and standalone rendering. A real actor cast a directional shadow onto the terrain.
- Interactive verification of the file picker and gizmo is pending. Extend the placement test level as each tool becomes usable.
- Release headless ImGui verification painted 117 instances across a chunk seam and left the bare strip clear. A repeated stroke added no duplicates, erasing one side preserved the other side, and Undo, Redo, save, and reload preserved the expected instances and transforms.
- Release D3D12 verification on an RTX 3070 Ti Laptop checked G-buffer coverage, directional shadows, and rendering with the depth prepass enabled and disabled. A grass instance was hidden after the terrain under it became bare. The Deploy staging check preserved the grass asset and instance data. GPU pass timings and interactive brush verification are pending.
