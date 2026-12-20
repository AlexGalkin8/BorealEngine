# 059 — Material inspector and instances

Status: planned. Priority: P0. Stage: E4.

## Starting point

[Details](../../editor/source/editorworkspace.cpp) edits transforms. The
[importer](../../engine/include/engine/core/asset/modelloader.h) already supplies
PBR factors and textures to the [mesh cache](../../engine/source/render/source/rendermeshcache.cpp).
Start by displaying the slots of the selected mesh in an existing level.

## Steps

1. Show each slot, source material and texture bindings. Show inherited values,
   local changes and Reset. Allow per-instance base color, metallic, roughness,
   normal strength, emissive color and intensity edits. Preview on a sphere,
   cube, plane and the selected geometry.
2. Store sparse overrides against the actor and a reproducible slot binding.
   Use [053](053-editor-edit-history.md) for edits and [055](055-editor-object-identity.md)
   for stable actor references. Keep legacy levels and shared assets intact.
3. Support reusable material instances, texture replacement, alpha mode and
   cutoff, double-sided rendering and the applicable texture color spaces.
   Refresh affected draw lists, shadows and supported GI inputs. Include
   override dependencies in [Deploy validation](057-editor-asset-validation.md).
4. Explain unsupported material features or GI paths in the inspector. Check
   visible emission and illumination of a nearby surface separately.

## Acceptance criteria

- Change one of two instances of the same model. Verify the other instance and
  source file stay unchanged through undo, redo, reset, Play and save/reload.
- Inspect albedo, metallic, roughness and normals in the PBR test scene.
  Check a masked silhouette in depth and shadows and a blended slot in the
  transparency pass. Verify texture overrides in a packaged level.
- Test two emissive panels for [052](052-led-gi-showcase-scene.md) or use a
  small fixture until the arena is ready. Record which GI modes respond.
