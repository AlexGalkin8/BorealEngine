# 073 — Prefabs

Status: planned. Priority: P2. Stage: E10.

## Starting point

The [level writer](../../editor/source/levelstorage.cpp) stores individual
model entries and Outliner folders. Build on [persistent IDs](055-editor-object-identity.md),
[object groups](056-editor-multi-selection.md) and [managed assets](057-editor-asset-validation.md).

## Steps

1. Save a selected group of models and lights as a versioned project prefab
   with a root pivot, local transforms, child IDs and explicit dependencies.
   Start with one level of composition. Reject cycles and unresolved references.
2. Place linked instances from the [Content Browser](058-editor-content-browser.md).
   Remap internal references for each instance. Support local transform and
   [material](059-editor-materials.md) overrides, revert and unpack.
3. Preview source updates across levels. Preserve explicit overrides and
   report removed or ambiguous targets before applying a change. Define the
   runtime representation and include dependencies during packaging.

## Acceptance criteria

- Save a lamp assembled from a mesh and light. Place two copies, override
  one material, then change the source light. Both lights update and only
  one material retains the override after reopening.
- Undo placement, revert and unpack. Verify identities and selection on redo.
  A failed update leaves existing instances usable.
- Package a second level using the same prefab. Verify both copies and their
  assets in Play and Deploy without editor-only dependencies.
