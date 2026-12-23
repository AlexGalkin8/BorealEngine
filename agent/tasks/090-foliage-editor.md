# 090 — Foliage Editor: placement, masks and manual edits

Status: planned. Priority: P1 for E8 and M7.
Dependencies: [069 terrain and foliage layers](069-editor-terrain-layers.md),
the relevant [053 history](053-editor-edit-history.md) and
[057 asset validation](057-editor-asset-validation.md) slices. Start with
the current mesh-based brush and connect [091 Vegetation Assets](091-vegetation-asset-editor.md)
as the asset contract becomes available.

## Starting point

The existing [Foliage mode](../../editor/source/editorworkspace.cpp) selects one
grass model, paints or erases in the terrain viewport, and controls radius,
density and scale variation. The [brush](../../editor/source/foliagebrush.cpp)
uses world-anchored candidates, cover-mask sampling and randomized yaw.
The current [foliage layer](../../engine/include/engine/scene/foliage.h) holds
one model and up to 65,536 instances. XZ are stored in world space and terrain
elevation is supplied at render time. The level writer persists these instances.

## Steps

1. Extend the existing Foliage mode into a dedicated editor with species/layer
   palette, enable/visibility and active layer selection, a placement preview
   and instance counts. Use the multi-layer terrain data from 069 and reuse
   existing paint/erase behavior. Retain old single-layer placement on migration.
2. Add density per area, brush pressure/falloff, scale and rotation ranges,
   optional slope alignment, minimum spacing, height/slope/material or layer
   weight filters, and selection of a stable placement seed. Test deterministic
   candidate IDs and bounded density across terrain chunks.
3. Add a selection/region fill tool with preview, clear and undo. Author
   exclusion masks or volumes around buildings, roads and water, using terrain
   masks and [039 road splines](039-level-population-tools.md#3-roads) where
   available. Show rejection reasons and keep density preview consistent with
   applied placement rules. Explicitly define whether exclusions affect existing
   manual instances and generated candidates; show conflicts for author review.
4. Support individual placement correction, removal and transform overrides.
   Distinguish generated instance identity, authored additions and exclusion
   or deletion overrides. Preserve them on regeneration or terrain editing.
   Update grounding from current terrain heights and normals; report when
   changes make an instance violate placement rules. Reevaluate affected
   regions incrementally and let authors explicitly accept or regenerate
   candidates when placement filters change.
5. Reuse [061](061-editor-render-settings.md), [066](066-editor-debug-views.md)
   and [075](075-editor-asset-audit.md) for per-species counts, density and
   exclusion masks, LOD, wind response, overdraw and resource/time statistics.
   Connect species references, per-layer overrides and wind preview from 091
   and the Environment Editor.

## Acceptance criteria

- Paint and erase at least two plant species, fill a bounded region and keep
  grass outside a road/building exclusion. Check density and slope/material
  filters, seams, selection, repeatability, undo/redo and save/reopen.
- Raise and lower the terrain across a populated chunk boundary. Verify
  grounding, normal alignment where enabled, and stable identities for
  unaffected instances. Regenerate a seeded region after adding, removing and
  moving individual instances, and confirm the authored overrides survive.
- Migrate a single-layer legacy level and verify placement parity in Editor,
  Play and Deploy. Validate missing Vegetation Asset references in packaged
  levels. Exercise maximum density without overrunning the supported limits.
- In 64 m and 128 m scenes, record authoring latency, instance counts,
  CPU/GPU cost, VRAM and affected render passes at 1920 × 1080. Compare matched
  coverage with the existing brush and record diagnostic mode limitations.
