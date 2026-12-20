# 058 — Content Browser and reimport

Status: planned. Priority: P0. Stage: E3.

## Starting point

**Add Model** and **Place Objects** use file dialogs. The [resource manager](../../engine/source/scene/source/resourcemanager.cpp)
caches models by path. [Level storage](../../editor/source/levelstorage.cpp)
persists imported node edits by index, which may change after a new export.

## Steps

1. List models, materials, textures and HDR environments under the project data
   root. Add folder navigation, search, type filters and source paths. Reuse
   [057](057-editor-asset-validation.md) for import, dependency and usage queries.
2. Generate thumbnails for visible entries on demand. Bound the preview cache
   and invalidate it on source changes. Keep navigation responsive in Intel Sponza.
3. Drag a model into the viewport through the placement preview or assign a
   compatible asset to a Details field. Reuse existing commands for undo.
4. Add explicit Reimport. Load candidate data separately and show changes to
   node and material slot bindings before replacing shared resources. Resolve
   ambiguous overrides explicitly and preserve the current asset on failure.
   Retire replaced GPU data after its last use.

## Acceptance criteria

- Find a model by type and name, place two instances, undo one and reopen the
  level. Both the remaining instance and its dependencies resolve.
- Reimport a changed texture and verify all intended uses refresh. Reorder
  nodes in a fixture and verify edits stay with the intended nodes or produce
  a conflict. Cancel and retry a failed import without losing scene edits.
- Record thumbnail memory and navigation latency on a cold and warm catalog.
  Switching projects clears stale previews and references.
