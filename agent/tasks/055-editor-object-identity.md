# 055 — Stable object IDs, renaming and duplication

Status: in progress. Priority: P0. Stage: E2.

Mesh placements, point lights and area lights now persist object and component IDs in existing scene records. See [binary level checks](../../editor/tests/binarylevelcheck.cpp). Outliner rename, duplication gestures and gizmo space selection remain open.

## Starting point

[Level storage](../../editor/source/levelstorage.cpp) renumbers source model indices
after saving. [StaticMeshActor](../../engine/include/engine/scene/actor.h) can clone
an instance with node overrides. Use [053](053-editor-edit-history.md) for edits.

## Steps

1. Define persistent IDs scoped to the level for authored objects, starting with
   model instances and lights. Keep labels, asset paths and import indices separate.
   Assign missing IDs on legacy load and persist on explicit save. Diagnose duplicate
   IDs before resolving references. Preserve imported node overrides.
2. Add Rename to the Outliner and Details. Show distinct entries for names that
   match. Keep the original asset name and file path when a label changes.
3. Duplicate a selected model with Ctrl+D, then support Alt-drag on its gizmo.
   Share the source asset, copy instance settings and folder membership, assign
   a fresh ID and select the copy. Treat duplication and movement as one edit.
4. Add a Local/World selector for supported gizmo operations. Explain disabled
   combinations where a transform would require shear. Preserve existing defaults.

## Acceptance criteria

- Open a legacy level, rename two instances, save, reorder and reopen. IDs and
  overrides follow the correct objects. Detect duplicate IDs in a malformed copy.
- Use Ctrl+D and undo the duplicate. Then Alt-drag an edited model and undo
  that gesture once. Redo restores the same copy ID and transform. Cancelling
  an Alt-drag leaves no new object or command.
- Move a rotated actor along local and world X. Confirm distinct expected positions
  after reload and verify an imported child still respects its parent's transform.
