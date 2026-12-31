# README image credits and capture notes

The [project overview](../../README.md) uses saved images. Their exact
source revisions cannot be inferred from the files alone.

| Image | Source and preparation |
|---|---|
| [Editor workspace](editor-workspace.png) | User-supplied 1919 × 1021 PNG showing the viewport, hierarchy, transform and gizmo. Preserved at its original size. |
| [PBR materials](pbr-materials.png) | Native 1920 × 1080 Assimp GLB capture with 52 mesh instances and 8,134 triangles. |
| [Alpha blending](alpha-blending.png) | Native 1920 × 1080 close-up with a caption appended. The capture harness omitted neighboring test objects. |
| [Shadow filtering](shadow-filtering.png) | Matched PCF and PCSS captures with a downsampled overview and native-resolution detail crops. The source angular radius was 5 degrees. |

## Artwork

**PBR Material Test.** by [ft-lab](https://ft-lab.github.io/gltf.html).
The [original file](https://ft-lab.github.io/gltf/pbr_material/gltfTest_PBRMaterial.glb)
declares [CC0](https://creativecommons.org/publicdomain/zero/1.0/) in `asset.extras`.
The author also lists [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) on the sample page.
Boreal changed texture addressing, colors and alpha gradients and rendered the test in its own scenes.
The directional-shadow comparison uses engine test geometry with identical
camera and light settings.

The [December 1, 2026 capture notes](../../agent/devlog/media/2026-12-01/README.md)
record sources, settings and hashes for the rendering examples. See the
[import](../../agent/devlog/media/2026-12-01/import-capture-sources/),
[material](../../agent/devlog/media/2026-12-01/material-capture-sources/) and
[shadow](../../agent/devlog/media/2026-12-01/shadow-capture-sources/) folders.

## Earlier captures

[The earlier editor JPEG](editor-workspace-source.jpg) came from an automated
capture of a local Release build with the Showcase material test open. Only
selection and window layout changed. The scene was left unsaved. The current
PNG came separately from `codex-clipboard-1bf23451-9b4f-4bb3-8735-bf6d1323a8f7.png`.
The [rabbit screenshot](rabbit.png) is also retained for historical reference.
