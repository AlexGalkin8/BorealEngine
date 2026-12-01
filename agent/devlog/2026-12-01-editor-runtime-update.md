# Editor and runtime update

- Status: draft; not published.
- Account: @alexandgalkin.
- Baseline: `9d66e88..353e0e3`; the earlier rendering thread remains separate.
- Verification: current source and commit history inspected. No new builds, launches or performance measurements in this documentation task.
- Excludes untracked RmlUi and scene 606 assets.
- Publication URL: pending.

## X thread

### Post 1

1/3 BorealEngine now has a level editor: project creation, Outliner, viewport picking, transform gizmos, undo/redo, and level saving.

Play runs a copy of the scene in the viewport or fullscreen. The renderer is becoming part of a usable game-development workflow.

### Post 2

2/3 The editor can now package a single level or a multi-level project as a Windows x64 Deploy build.

Generated C++ projects include Debug, Release and Deploy configurations. Deploy stages game data, shaders and runtime DLLs, without the developer UI.

### Post 3

3/3 Level transitions now import scenes and prepare material textures on worker jobs. Texture uploads are batched on the graphics queue; activation waits for the upload fence.

The current level stays active during preparation.

https://github.com/AlexGalkin8/BorealEngine

## Media to record

1. Editor video, 15–25 seconds: select an object by clicking the viewport, move it with a gizmo, undo/redo, then enter and exit Play. Use a saved test level with confirmed artwork rights.
2. Packaging video or two screenshots: Package Project level selection and the resulting standalone game. Show only a build that actually completed; do not present a dialog as proof of a runnable package.
3. Runtime transition video: trigger a request once from game code and show the old and new scene. A video alone does not prove absence of stalls; include a profiler trace only if measured and explained.

No new media has been captured for this draft. Do not reuse old renderer images as evidence of editor or transition behavior. Post 1 can stand alone if only editor media is available; remove numbering in that case.

## Editor screenshot follow-up

The existing Release editor was launched, BorealShowcase opened and its material-test scene captured with Outliner, selected actor properties and transform gizmo visible. Screenshot: `docs/images/editor-workspace.png`; original JPEG retained beside it. No model transform was changed or level saved. This still image verifies the visible editor UI, not Play, undo, packaging or transition behavior. The local binary revision has not been established. It can accompany Post 1 while a workflow video remains pending.
