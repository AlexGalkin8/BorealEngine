# 076 — Project settings and console

Status: planned. Priority: P2. Stage: E10.

## Starting point

The [settings loader](../../engine/source/engine/source/settings.cpp) and
[input bindings](../../editor/data/input.json) provide existing configuration
formats. The [workspace](../../editor/source/editorworkspace.cpp) can already
set the startup level. Extend these workflows with explicit persistence rules.

## Steps

1. Show the active project's startup level, window size, rendering defaults
   and action bindings. Display the settings file being edited. Validate
   ranges, levels and key conflicts. Label changes needing a restart.
2. Preview edits separately from saved defaults. Save only confirmed fields,
   preserve unrelated entries and support reverting to the last saved state.
   Keep [personal preferences](072-editor-workspace.md) outside project files.
3. Add a development console with registered engine commands, help, completion,
   argument checks, history and output in [062](062-editor-diagnostics.md).
   Start with querying and toggling an existing render setting. Use the same
   controls as [061](061-editor-render-settings.md) and keep overrides temporary.

## Acceptance criteria

- Change one graphics default and one binding in a generated project. Restart
  the editor and game and confirm they agree. Verify other projects and
  unrelated keys remain unchanged.
- Reject malformed input and simulate a failed save. Reopen the last valid
  configuration without losing user data.
- Query, set and reset a temporary value. Check unknown commands, text focus
  during Play and absence of development console UI in Deploy.
