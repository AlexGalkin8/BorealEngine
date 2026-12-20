# 071 — Play controls and project launch

Status: planned. Priority: P2. Stage: E10.

## Starting point

The [viewport host](../../engine/include/engine/viewporthost.h) supports Play,
fullscreen, Stop and keeping terrain changes. The [project browser](../../editor/source/projectbrowser.cpp)
wires sample callbacks into the editor. A generated project also has its own
[game entry point](../../editor/templates/main.cpp.in).

## Steps

1. Add Pause, Resume, Step Frame and Restart to viewport Play. Advance game
   and scene simulation together by exactly one configured step on demand.
   Keep the editor UI responsive and preserve input focus on transitions.
2. Restart from the original Play snapshot. Preserve the explicit choice to
   retain terrain edits only where the current Play session supports it.
3. Add Run Project for the selected saved level using the project's built
   executable and working directory. Define the level override for generated
   games and handle missing builds or unsupported overrides explicitly.
   Keep the startup level unchanged. Distinguish this launch from scene preview.

## Acceptance criteria

- Use a moving model. While paused its transform stays fixed across redraws.
  Step once, compare against one simulation tick, resume and restart.
- Check fullscreen, focus loss, Escape and both terrain stop choices. Verify
  authored state, selection and undo history after Play.
- Add a recognizable game-only action in a generated test project. Launch a
  non-startup level and verify that action runs. A missing executable yields
  an actionable message without closing the level.
