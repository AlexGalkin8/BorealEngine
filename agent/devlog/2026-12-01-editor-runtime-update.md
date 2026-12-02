# Editor and runtime update

- Status: final text prepared; media selection partially ready; not published.
- Account: @alexandgalkin.
- Baseline: `9d66e88..353e0e3`; the earlier rendering thread remains separate.
- Verification: current source and commit history inspected. No new builds, launches or performance measurements in this documentation task.
- Excludes untracked RmlUi and scene 606 assets.
- Publication URL: pending.

## Final X copy

### Post 1

1/3 BorealEngine has grown beyond a renderer: it now has a level editor.

Project creation, viewport picking, model hierarchy, transform gizmos, undo/redo and level saving are in place. Play runs a copy of the scene in the viewport or fullscreen.

### Post 2

2/3 The editor can package one level or a multi-level project into a Windows x64 Deploy build.

Generated C++ projects include Debug, Release and Deploy configurations. Deploy stages assets, shaders and runtime DLLs, leaving out the developer UI.

### Post 3

3/3 Level changes now use worker jobs for scene import and texture preparation. Texture uploads are batched on the graphics queue; activation waits for the upload fence.

The current level stays active during preparation.

https://github.com/AlexGalkin8/BorealEngine

## Media to record

1. Editor video, 15–25 seconds: select an object by clicking the viewport, move it with a gizmo, undo/redo, then enter and exit Play. Use a saved test level with confirmed artwork rights.
2. Packaging video or two screenshots: Package Project level selection and the resulting standalone game. Show only a build that actually completed; do not present a dialog as proof of a runnable package.
3. Runtime transition video: trigger a request once from game code and show the old and new scene. A video alone does not prove absence of stalls; include a profiler trace only if measured and explained.

No new media has been captured for this draft. Do not reuse old renderer images as evidence of editor or transition behavior. Post 1 can stand alone if only editor media is available; remove numbering in that case.

## Editor screenshot follow-up

The existing Release editor was launched, BorealShowcase opened and its material-test scene captured with Outliner, selected actor properties and transform gizmo visible. Screenshot: `docs/images/editor-workspace.png`; original JPEG retained beside it. No model transform was changed or level saved. This still image verifies the visible editor UI, not Play, undo, packaging or transition behavior. The local binary revision has not been established. It can accompany Post 1 while a workflow video remains pending.

## Final media selection

| Post | Selected media | Availability |
|---|---|---|
| 1 | docs/images/editor-workspace.png, original user-supplied 1919 x 1021 PNG | Ready. Shows viewport, hierarchy, gizmo and selected object properties. Optional workflow video adds picking, undo and Play evidence. |
| 2 | 15–25 s packaging clip: choose levels/startup, cut to a completed build, open output and launch the packaged game | Recording needed. If only stills are possible, use the Package Project selection and the successfully launched game as two attachments. |
| 3 | 10–20 s runtime clip: current scene, one level-change trigger, destination scene | Recording needed. Use a game with a real level-change callback and both levels included. No invented progress UI, hitch-free label or unmeasured speed claim. |

For Post 1 video: click a visible object, perform one obvious gizmo move, undo/redo, enter Play, then return to editing. Record a disposable saved test level; do not overwrite work merely to make media.
For Post 2, show a fresh temporary output folder in the clip. Long build waiting may be cut with an explicit time-cut transition. Never imply the cut demonstrates build speed.
For Post 3, use visibly different camera positions or test levels so the transition is unambiguous. A before/after screenshot pair is weaker evidence than a continuous clip and is not the preferred attachment.

Publishing order: root Post 1, then reply Post 2 to it, then reply Post 3 to Post 2. Attach media to the corresponding post. The repository link belongs to Post 3; no hashtags are required. If only Post 1 media is ready, record the other clips before posting the whole thread.
