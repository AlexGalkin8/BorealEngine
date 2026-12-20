# 072 — Workspace and preferences

Status: planned. Priority: P2. Stage: E10.

## Starting point

The [workspace](../../editor/source/editorworkspace.cpp) lays out a viewport
and a resizable sidebar. The [camera](../../engine/include/engine/scene/camera.h)
exposes a perspective projection and the editor uses project input defaults.

## Steps

1. Split the Outliner, Details, viewport and tool panels into rearrangeable
   windows. Check docking support in the current ImGui integration. Preserve
   the existing layout as a reset option and keep changes in engine-owned code.
2. Save named layouts, shortcut assignments, mouse sensitivity and navigation
   speed in per-user preferences. Detect conflicting bindings, restore defaults
   and keep [project input settings](076-editor-project-settings.md) independent.
3. Add top, front and side orthographic views with pan, zoom, focus and a
   return to the previous perspective. Start with one active viewport.
   Check projection assumptions in culling, depth reconstruction, rays,
   grid and gizmos. Flag unsupported effects while in orthographic mode.

## Acceptance criteria

- Rearrange panels and restart. Restore a usable default after a monitor
  or DPI change and after loading invalid preferences.
- Remap a shortcut, type in a text field and run Play. Verify only the focused
  context receives the command. Project files remain unchanged.
- Align objects in three views and check picking and grid scale with
  [fixed resolution](063-editor-camera-bookmarks.md) on and off. Return to
  perspective with the saved framing and authored game camera intact.
