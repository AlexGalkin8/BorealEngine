# README image credits and capture notes

These images are real BorealEngine rendering captures prepared on December 1, 2026. They are saved results, not live previews of the current checkout.

| Image | Source | Notes |
|---|---|---|
| editor-workspace.png | User-supplied editor window screenshot | Original 1919 x 1021 PNG; Viewport, model hierarchy, selected actor transform and gizmo; no cropping or resizing |
| pbr-materials.png | GLB imported through Assimp | Native 1920 x 1080 capture; 52 mesh instances, 8,134 triangles |
| alpha-blending.png | Material close-up capture | Native 1920 x 1080 render with a caption appended; neighboring test objects omitted in the capture harness |
| shadow-filtering.png | Directional shadow test scene | Matched PCF/PCSS captures; downsampled overview and native-resolution detail crops; 5-degree source angular radius |

## Artwork

The material-test GLB identifies itself in `asset.extras` as **PBR Material Test.** by **ft-lab**, licensed **CC0 (Public domain)**: https://creativecommons.org/publicdomain/zero/1.0/.

The directional-shadow scene uses engine test geometry. The images compare filtering under identical camera/light settings; they do not claim performance improvements.

Native captures, settings, hashes and capture harnesses are recorded in `agent/devlog/media/2026-12-01/import-capture-sources/`, `material-capture-sources/` and `shadow-capture-sources/`.

The older rabbit.png is retained as a historical screenshot and is no longer used on the landing page.

The editor screenshot was captured from `editor/build/bin/x64/Release/Editor.exe` with the BorealShowcase material-test scene open. Only selection and window layout were changed; the scene was not saved. The executable is a local build; its exact source revision is not established by the screenshot. Original capture: `editor-workspace-source.jpg`.

The main `editor-workspace.png` was replaced with the user-supplied PNG (`codex-clipboard-1bf23451-9b4f-4bb3-8735-bf6d1323a8f7.png`). The previous automated capture is retained as `editor-workspace-source.jpg`; it is not the source of the replacement PNG.
