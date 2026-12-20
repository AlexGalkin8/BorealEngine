# 063 — Camera bookmarks and fixed render resolution

Status: planned. Priority: P1. Stage: E6.

## Starting point

[EditorWorkspace](../../editor/source/editorworkspace.cpp) sizes the viewport
from the available panel space. [Engine](../../engine/source/engine/source/engine.cpp)
resizes the render targets to match and uses separate editor and Play cameras.

## Steps

1. Save named, level-scoped bookmarks with pose, vertical FOV and clip planes.
   Add shortcuts to store and recall them. Persist bookmarks across restarts
   and expose the camera values to [render comparison](064-editor-render-comparison.md).
2. Preview the game camera and align the viewport to it. Offer an explicit,
   [undoable](053-editor-edit-history.md) action to create or update the game
   camera from the viewport. Preserve authored settings during navigation.
3. Keep automatic sizing and add a fixed target, starting at 1920 × 1080.
   Fit the image with its original aspect ratio. Share the displayed image
   rectangle with picking, gizmos, guides, brush tools and Play input.
   Map image coordinates to render pixels and ignore clicks in the margins.

## Acceptance criteria

- Save two Cornell Box views, restart and recall each with the same camera
  parameters and framing. Verify that bookmarks stay local to their level.
- Resize the sidebar and window at two DPI scales. The locked render target
  stays at 1920 × 1080. Picks and guides align at the center and edges.
- Exercise camera creation, undo, Play, Stop and return to automatic sizing.
  Verify that navigating or previewing alone leaves the level unchanged.
