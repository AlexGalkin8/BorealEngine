# 075 — Scene statistics and asset audit

Status: planned. Priority: P2. Stage: E10.

## Starting point

[Scene objects](../../engine/include/engine/scene/scene.h) can share meshes
and textures. Use [asset dependencies](057-editor-asset-validation.md) and
[render counters](061-editor-render-settings.md) to explain resource costs.

## Steps

1. Add Scene Statistics for authored objects, lights, mesh instances, unique
   meshes, triangles, materials and textures. Show submitted per-frame counts
   separately and identify the active LOD and culling context where available.
2. Add an Asset Audit table with source size, packaged bytes, dimensions, mip
   counts and GPU allocation information when available. Show estimate sources
   and sort by cost. Link entries to the [Content Browser](058-editor-content-browser.md).
3. Trace references from selected levels and other declared roots. Show
   expensive, missing, duplicate and potentially unused assets with the reason
   for each flag. Mark dynamic or unknown references. Keep the audit read-only.

## Acceptance criteria

- Place ten copies of one mesh with one shared material. Verify distinct
  instance and unique resource counts. Move the camera and confirm only
  view-dependent counters react to culling.
- Compare one known texture against its actual format, mip chain and package.
  Shared allocations must not inflate the total.
- Test a shared asset, an unreferenced fixture and a runtime-only reference.
  Switch between one level and the whole project and inspect the dependency
  paths. The audit leaves all source assets intact.
