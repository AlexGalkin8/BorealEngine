# 054 — Save levels under new names and recover unsaved work

Status: planned. Priority: P0. Stage: E1.

## Starting point

[Level storage](../../editor/source/levelstorage.cpp) replaces JSON through a
temporary file. The [workspace](../../editor/source/editorworkspace.cpp) prompts
before closing and backs up deleted levels. Use the saved revision from
[053](053-editor-edit-history.md) to distinguish manual saves from recovery copies.

## Steps

1. Separate snapshot serialization from changing the active path, saved revision
   and source model indices. Report the failed operation, path and reason.
2. Add Save Level As for a new, validated level name. Preserve model references,
   node overrides, folders, terrain, foliage and custom fields. Resolve relative
   assets against the original project and level. Activate the copy only on success.
3. Keep a bounded set of previous manual saves and periodic snapshots of dirty
   levels per project and level, outside level discovery and Deploy. Snapshot
   completed edits only. Exclude Play state. Rotate copies after a successful write.
4. On restart, show recovery candidates with timestamps. Allow preview, restore
   as unsaved work, save as a new level or dismiss. Keep the original intact.

## Acceptance criteria

- Save a modified level under a new name, restart and open both. Check their
  distinct contents, shared asset references and unchanged project startup level.
- Simulate interruption after an autosave and during the next write. Recover the
  latest complete snapshot and verify the manual save still opens independently.
- Test a name collision and a write failure. The active level, dirty flag and
  last good copies survive. No backup appears in the level or package selectors.
