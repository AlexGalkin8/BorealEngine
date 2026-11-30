# README image credits and capture notes

These images are real BorealEngine rendering captures prepared on December 1, 2026. They are saved results, not live previews of the current checkout.

| Image | Source | Notes |
|---|---|---|
| pbr-materials.png | GLB imported through Assimp | Native 1920 x 1080 capture; 52 mesh instances, 8,134 triangles |
| alpha-blending.png | Material close-up capture | Native 1920 x 1080 render with a caption appended; neighboring test objects omitted in the capture harness |
| shadow-filtering.png | Directional shadow test scene | Matched PCF/PCSS captures; downsampled overview and native-resolution detail crops; 5-degree source angular radius |

## Artwork

The material-test GLB identifies itself in `asset.extras` as **PBR Material Test.** by **ft-lab**, licensed **CC0 (Public domain)**: https://creativecommons.org/publicdomain/zero/1.0/.

The directional-shadow scene uses engine test geometry. The images compare filtering under identical camera/light settings; they do not claim performance improvements.

Native captures, settings, hashes and capture harnesses are recorded in `agent/devlog/media/2026-12-01/import-capture-sources/`, `material-capture-sources/` and `shadow-capture-sources/`.

The older rabbit.png is retained as a historical screenshot and is no longer used on the landing page.
