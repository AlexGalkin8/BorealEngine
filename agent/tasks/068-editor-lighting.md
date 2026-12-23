# 068 — Light placement and environment editing

Status: planned. Priority: P1. Stages: E7 and E8.

## Starting point

The [workspace](../../editor/source/editorworkspace.cpp) has point light guides,
a directional light gizmo, HDR selection and exposure controls. Add Point Light
and Add Area Light use the game camera. The [level writer](../../editor/source/levelstorage.cpp)
already saves diffuse IBL intensity, the point shadow map budget, fog and area lights.
Fog and area light rendering are pending.

## Steps

1. **E7.** Place lights from the editor camera or at a [cursor hit](067-editor-blockout.md)
   with an adjustable offset. Reuse [point light picking](../../engine/source/engine/source/debugmenu.cpp)
   in viewport coordinates. Show the selected radius and toggle overlapping influence volumes.
2. Add colour temperature, copy and paste of compatible light properties,
   [multi-light editing](056-editor-multi-selection.md) and named light presets.
   Preserve transforms by default. Make each batch one [undoable edit](053-editor-edit-history.md).
3. **E8.** Supply the HDR preview, sky intensity, diffuse IBL, exposure, point
   shadow map budget, sun direction and colour, and fog controls to the dedicated
   [Environment Editor](088-environment-editor.md). Use its reusable asset,
   preset and time-of-day workflow.
4. Add HDR rotation with matching sky, IBL and reflection directions. Track
   renderer support for these controls. Keep the existing pending indicators
   for fog and area lights until each effect has verified rendering.
5. Keep directional lighting and environment profiles consistent with the sun
   path, wind and weather controls in [088](088-environment-editor.md) and
   [089](089-weather-editor.md). The Environment Editor owns their authoring.

## Acceptance criteria

- With the game camera facing away, place and pick a light after resizing the
  viewport. In `many_lights`, batch edit two lights, undo once, then verify
  unaffected lights, positions and the saved shadow budget after reload.
- On Intel Sponza, switch between two presets at fixed exposure. Verify a
  recognisable HDR feature against a reflection after rotation. Reopen the
  level and confirm the sun pose, light colours and IBL intensity in Play.
