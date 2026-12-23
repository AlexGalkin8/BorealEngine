# 091 — Vegetation Asset Editor and species assets

Status: planned. Priority: P1 for the first E8/M7 asset workflow;
P2 for procedural generation. Dependencies: [057](057-editor-asset-validation.md),
[058 Content Browser](058-editor-content-browser.md), the relevant
[059 material](059-editor-materials.md) and [060 preview](060-editor-asset-viewers.md)
slices. Connect the first species descriptor to [090](090-foliage-editor.md).
Advanced animation and shading controls follow their renderer implementations.

## Steps

1. Define a versioned Vegetation Asset that references an imported plant mesh,
   named/species metadata, materials and optional LOD meshes. Store authorable
   placement defaults, bounds, root pivot and scale/orientation conventions.
   Provide create, duplicate, edit, preview, validation and dependency staging.
   Migrate directly referenced foliage models to compatible species assets with
   the same effective rendering and placement defaults.
2. Add an isolated species preview with orbit and close/distant views, an
   optional reference grid and day/backlight presets. Expose material slots,
   color variation and, when implemented, two-sided/transmission parameters
   for leaves. Support existing material assets and explicit per-species
   overrides. Keep source mesh/material data reusable across species.
3. Expose geometric LOD thresholds, draw distance, shadow participation,
   supported collision proxy/reference settings, and animation LOD when
   available. Validate distance ordering and preview the selected LOD and
   bounds. Connect root/branch/leaf stiffness, bend mask, wind influence and
   animation parameters to [084 shared wind](084-shared-wind.md) and
   [085 scalable vegetation](085-scalable-vegetation.md). Preview calm,
   steady wind and gusts with the common wind settings; expose unavailable
   rendering and physics features explicitly.
4. Let the Foliage Editor and future [092 Biome Editor](092-biome-editor.md)
   choose the same species asset with optional authored placement overrides.
   Provide a way to inspect affected levels before changing shared assets.
   Invalidate dependent previews and generated metadata only as needed.
5. **P2.** Following the parametric tree experiment in [085](085-scalable-vegetation.md),
   add a seed-based generator for a single tree type with trunk/branch geometry,
   crown and leaf placement, stiffness/animation metadata, preview and baked
   mesh output. Preserve source parameters and stable asset identity when
   rebaking. Investigate a node graph after the parameterized workflow works.

## Acceptance criteria

- Create grass and pine species using imported geometry, tune their supported
  parameters in the preview, and reuse both in two levels. Save/reopen and
  stage all supported referenced assets in Deploy. A missing LOD or invalid
  material/reference is reported before using the affected asset.
- Verify a material or wind-response edit, LOD transitions, draw-distance and
  shadow controls in the preview and in a planted level for supported features.
  Exercise undo, shared asset update, duplication and preview without mutating
  unrelated level viewport or dirty state.
- For the later generator, rebake one species twice with the same seed and
  compare output. Change a branch parameter, preview and undo it, then validate
  mesh/material/animation data and that existing foliage references survive.
- Record model/LOD triangles, texture and geometry memory, preview resource
  lifetime and comparable scene pass timings for imported and generated species.
