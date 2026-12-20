# 053 — Complete the editor's undo history

Status: planned. Priority: P0. Stage: E1.

## Starting point

[EditorWorkspace](../../editor/source/editorworkspace.cpp) already records transforms,
camera edits, area lights and terrain strokes. Exposure, many light and fog settings
and folder edits can still mark the scene dirty without recording a command.

## Steps

1. Start with exposure. Capture the state before a gesture and its final value.
   Merge consecutive updates only within that gesture on the same target and property.
2. Cover directional and point lights in Details and the viewport, fog, and folder
   creation and renaming. Audit all remaining changes to saved level data.
   Keep selection, navigation and temporary debug settings outside level history.
3. Derive the unsaved state from the current revision and last successful save.
   Keep revisions distinct across branches. Clear history on a successful level switch.
4. Add an Undo History panel with command labels, current position and saved revision.
   Navigate through the same undo and redo operations as the keyboard shortcuts.

## Acceptance criteria

- Save, move a model, then drag Exposure. The first undo restores exposure alone.
  The second restores the model and clears the unsaved indicator. Redo both edits.
- Edit two lights, delete one, then undo the deletion and the last edit. Verify the
  intended light changes. Repeat with a folder rename, a fog edit and a terrain stroke.
- After undoing past a save, a new edit removes the redo branch and stays dirty.
  A failed save preserves history and the previous saved revision.
