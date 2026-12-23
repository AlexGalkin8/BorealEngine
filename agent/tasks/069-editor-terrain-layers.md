# 069 — Terrain materials, mask previews and foliage layers

Status: planned. Priority: P1. Stage: E8.

## Starting point

[Terrain Editor](../../editor/source/editorworkspace.cpp) imports heightmaps,
sculpts terrain and paints the cover mask. It exposes a base material picker.
The [level writer](../../editor/source/levelstorage.cpp) already saves the cover
material. The [foliage brush](../../editor/source/foliagebrush.cpp) paints one
model with cover-aware density, random yaw and variable scale.

## Steps

1. Add Choose, Clear and Tile Size for Terrain Cover using `Scene::setTerrainCover`.
   Reuse project-relative glTF/GLB validation and [edit history](053-editor-edit-history.md).
   Preserve the painted mask when clearing or replacing the material.
2. Preview the cover mask and subsequent layer weights. Export 16-bit grayscale
   PNG heightmaps with black/white elevations in metres recorded alongside the
   image. Match the importer's sample order and warn before clipping heights.
3. Extend the level format, rendering and Deploy staging for multiple material
   layers with paintable weights. Define blending and preserve the appearance
   of existing base/cover levels. Keep the [64 m and 128 m sizes](033-heightmap-terrain.md).
4. Support several foliage models with per-layer density, slope and elevation
   filters, scale and rotation ranges. Erase only the active layer by default.
   Use the existing [road spline plan](039-level-population-tools.md#3-roads)
   for a projected road crossing painted terrain. Use this multi-layer terrain
   data model and the existing brush as inputs to [090 Foliage Editor](090-foliage-editor.md)
   for area fill, exclusions, manual instance edits and regeneration.
5. Reference the reusable species data of [091 Vegetation Asset Editor](091-vegetation-asset-editor.md)
   with explicit per-layer placement and wind-response overrides as supported
   by [084](084-shared-wind.md). Preserve the current terrain grounding behavior
   and compatibility during migration.

## Acceptance criteria

- In BorealTerrain, assign cover without JSON edits, paint across a chunk seam,
  undo and redo, clear and restore the material. Verify the trail after reload.
- Reimport 257 × 257 and 513 × 513 exports using their recorded elevation ranges.
  Compare orientation and heights within one quantisation step plus float error.
- Paint two species on a slope. Check layer filters, bare patches, persistence
  and shadows in Play and Deploy. Record instance counts, memory and GPU time
  at 1080p against the current single-layer scene.
