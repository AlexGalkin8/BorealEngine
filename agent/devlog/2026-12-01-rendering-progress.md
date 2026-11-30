# Rendering progress — December update

- Status: draft; not approved or published.
- Account: @alexandgalkin.
- Previous overview: user confirmed publication; URL and final text not supplied. Draft assumes the November 25 general rendering overview as its content baseline.
- Source range: `3773e8a..d047da2`. Current working tree includes ongoing SSR changes, excluded from claims.
- Verification: commit diffs/history and owning source inspected; no new builds, runtime tests or captures performed for this draft. Existing image files do not establish the current runtime state.

## Prepared media

[Media package](media/2026-12-01/README.md): nine annotated PNG figures and one GIF assembled from saved development captures and implementation diagrams. Numbered files map to the eight posts. The exposure and tooling figures are diagrams, not runtime screenshots. No fresh flythrough, exposure comparison or PIX screenshot was recorded. Imported asset credits and final media approval remain pending.

Media revision: the weak earlier/updated TAA comparison and GIF were excluded from the upload package. A fresh AA-off/TAA fixed-camera capture of the motion_vectors scene now supplies 02c-aa-object-closeup.png and 02d-aa-edge-detail.png. Native 1280 x 720 images, 40 warm-up frames per mode, FXAA off; identical nearest-neighbor crops. Settings and source hashes are preserved under media/2026-12-01/aa-sources/. The remaining existing captures have their earlier provenance limitations.

Material media revision: the user rejected enlarged old material images. Four fresh close-up captures were rendered at native 1920 x 1080, with a closer camera and unrelated mesh slots omitted in memory. Native renders are preserved 1:1 with captions appended below them. The final filenames are 03d-alpha-fresh.png, 03e-vertex-colors-fresh.png, 03f-lit-unlit-fresh.png and 03g-emissive-fresh.png. Capture settings, harness, native PNGs and hashes are under material-capture-sources/. The glTF metadata identifies the material-test asset as "PBR Material Test." by ft-lab, CC0. No source-engine changes or scene-file changes were made for the captures.

## Source evidence

- AA: `3f53804`, `6fc1e64`, `406a8b6`, `b56aa01`; checked TAA implementation, shared shader and FXAA defaults.
- Materials: `0ee8aa0`, `d79d66d`, `7c43367`, `b06d77a`, `1bc3458`, `eac8bd2`, `df16590`, `82bf028`, `9f26382`, `e2735c6`.
- Shadows: `bee5fb9`, `1122a8b`, `b5cb2a8`; inspected cascade constants and PCSS blocker search.
- SSAO: `4ebbf4f`, `90f0e56`; checked shared filtering and task 019. Camera-motion testing remains open.
- Exposure: `4d5a37e`; checked pass and task 032. Target EV is applied immediately; temporal adaptation is pending.
- Import: `d047da2`; checked model loader extension routing. Does not establish full format compatibility.
- Tools: `90f0e56`, `56220b6`, `40584b1`; checked capture-tool documentation.

## Proposed thread and media

### Post 1

1/8 BorealEngine progress since the last rendering overview.

This update covers temporal AA, material import, cascaded soft shadows, SSAO filtering, exposure metering, and GPU debugging tools.

A closer look at each below.

#gamedev #graphicsprogramming

Media: Fresh 15–20 s scene flythrough with UI hidden. Identify scene asset and attribution.

### Post 2

2/8 Anti-aliasing: the G-buffer now includes motion vectors, and TAA has raster and compute implementations with jittered sampling and history reprojection.

FXAA is also implemented and enabled by default. TAA history has its own debug views.

Media: Slow pan with AA off / FXAA / TAA from matching framing. Add a motion-vector or TAA-history screenshot. Do not label raster/compute variants as performance improvements.

### Post 3

3/8 glTF materials now support vertex colors, emissive and unlit shading, alpha blending, double-sided rendering, texture transforms, and occlusion maps.

Material textures get mip chains, alongside fixes to PBR shading at edges and grazing angles.

Media: Two or three stills: transparency and vertex-color gradients; emissive/unlit materials; transformed textures or double-sided geometry. Include mip/edge comparison if it visibly adds information.

### Post 4

4/8 Directional shadows in BorealEngine now use three cascades with blended transitions.

Bilinear PCF smooths shadow-map edges. PCSS adds contact hardening: sharp near contact, with a wider penumbra farther from the caster.

PCF/PCSS and cascade atlas below.

Media: 04f-pcf-pcss-comparison-fresh.png and 04e-cascade-atlas-fresh.png. Fresh native 1920 x 1080 renders; 5-degree source angular radius labeled. PCF/PCSS share a camera and light; the atlas is a separate debug capture. Provenance in media/2026-12-01/shadow-capture-sources/.

### Post 5

5/8 Raster and compute SSAO share a 32-sample kernel and depth/normal-aware filtering.

The compute filter uses a shared-memory tile. AO modulates diffuse IBL; camera-motion stability is still being refined.

Raw/filtered AO and SSAO off/on below.

Media: 05a-ssao-mask-comparison-fresh.png and 05b-ssao-off-on-fresh.png. Fresh matched 1920 x 1080 compute-SSAO captures; native contact detail without enlargement. Radius 0.22, power 1.0, fixed camera/light/manual exposure, directional shadows disabled. Sources and settings are preserved in media/2026-12-01/ssao-capture-sources/. Camera-motion stability was not tested for this publication.

### Post 6

6/8 Exposure metering runs on the GPU using a 64-bin log-luminance histogram.

The 10th–90th percentile range determines the target EV for tone mapping. Manual EV control is also available.

Auto applies the target immediately; gradual eye adaptation is still pending.

Media: 06a-manual-ev-sweep-fresh.png and 06b-gpu-histogram-fresh.png. Fresh matched 1920 x 1080 shots at manual EV -2/0/+2 and Auto. The real GPU histogram contains 2,073,600 pixels; the target EV is -0.114359, matching a CPU resolve within 1e-4 EV. Native images, raw buffers, settings/hashes and harness are in media/2026-12-01/exposure-capture-sources/. No temporal-adaptation or performance claim is made.

### Post 7

7/8 Assimp is now BorealEngine's default model importer for glTF/GLB, OBJ, and FBX.

Meshes, materials and node transforms are converted into engine asset data before GPU resource creation.

Three static import tests below. TinyGLTF remains an optional glTF backend.

Media: 07a-assimp-glb-fresh.png, 07b-assimp-obj-fresh.png and 07c-assimp-fbx-fresh.png, in that order. Fresh native 1920 x 1080 renders with a caption strip appended, no render enlargement. GLB material test by ft-lab (CC0), generated textured OBJ torus, and Assimp phong_cube.fbx static fixture. Sources, harness, settings and hashes are in media/2026-12-01/import-capture-sources/. These are individual static import tests, not full format compatibility verification.

### Post 8

8/8 A look at the tools behind the renders: ImGui pass controls, ordered CPU/GPU timing trees, and PIX/RenderDoc frame capture.

Named GPU events make individual passes easier to inspect.

Code: https://github.com/AlexGalkin8/BorealEngine

Media: 08a-debug-interface-fresh.png and 08b-pix-capture-events.png. The first is a fresh real ImGui capture from a temporary Debug harness, with timing trees forced open in a local copy of DebugMenu. The second is an explicitly labeled visualization of a saved real PIX CSV export, not a PIX UI screenshot. Timings demonstrate tooling, not performance. Sources and hashes: media/2026-12-01/tooling-capture-sources/.

## Next step

Select fresh media, inspect captures, confirm imported asset credits, reconcile against the actual previous post if needed, and obtain final approval. No publication is authorized by this draft.

