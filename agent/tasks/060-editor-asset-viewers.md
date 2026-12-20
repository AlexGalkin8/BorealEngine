# 060 — Model and texture viewers

Status: planned. Priority: P2. Stage: E4.

## Starting point

The [model data](../../engine/include/engine/core/asset/modelloader.h) describes
texture roles and separate linear and sRGB mip chains. [Model uploads](../../engine/source/scene/source/resourcemanager.cpp)
can move CPU texture data out of the cache. Establish which data remains available
before selecting a preview path.

## Steps

1. Open an isolated Asset Viewer from [058](058-editor-content-browser.md) or
   a slot in [059](059-editor-materials.md). Orbit, zoom, frame the model and
   inspect its hierarchy, bounds, dimensions, submeshes and materials.
2. Add a Texture Viewer with channel selection, alpha, zoom, mip selection,
   dimensions, color interpretation, format, compression and size. Label
   imported source metadata and actual GPU resource metadata separately.
3. Reuse available views and centrally owned preview resources. Bound preview
   memory and release obsolete descriptors after the relevant GPU work completes.

## Acceptance criteria

- Inspect the same image in color and data roles. Compare a known channel
  and two mips with a capture. Report missing metadata explicitly.
- Open a model, inspect one slot, then return to the original level with
  camera, selection, history and dirty state unchanged.
- Resize and close previews while loading assets and switching scenes. Check
  repeated use for stale images, descriptor growth and debug-layer errors.
