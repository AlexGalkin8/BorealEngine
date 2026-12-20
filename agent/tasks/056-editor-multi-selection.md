# 056 — Multi-selection and group editing

Status: planned. Priority: P0. Stage: E2.

## Starting point

[EditorWorkspace](../../editor/source/editorworkspace.h) tracks a single actor,
node or scene item. Build on [053](053-editor-edit-history.md) and the stable
references in [055](055-editor-object-identity.md). Start with model instances.

## Steps

1. Share one ordered selection and active item across the Outliner and viewport.
   Support Ctrl toggles, Shift ranges and drag-box selection of visible objects.
   Keep imported node editing separate. Add editor-only Hide/Unhide and Lock.
   Extend selection to multiple lights for [068](068-editor-lighting.md).
2. Apply a shared transform delta, duplicate or delete as one undoable command.
   Support the active pivot, selection center and an editable custom pivot.
   Extend translation snapping with configurable rotation and scale steps.
3. Add Group/Ungroup and parent/child relationships independent of Outliner
   folders. Preserve world transforms on reparenting, reject cycles and unsupported
   shear, and apply a group transform only once to selected descendants.
4. Copy and paste within and across levels. Allocate new IDs, remap internal
   references, retain project asset links and report unresolved external references.
   Preserve the existing selection and scene if paste fails.

## Acceptance criteria

- Select several objects by both methods after resizing. Hidden objects stay out
  of viewport picks. Locked objects resist batch edits. Play uses authored visibility.
- Rotate and scale a parent and child about a custom pivot with snapping. Verify
  world transforms after undo, redo, ungrouping, reparenting and reopening.
- Paste a group into another level. Verify fresh IDs and internal links after
  reload. Undo paste or batch deletion in one step and check the full hierarchy.
