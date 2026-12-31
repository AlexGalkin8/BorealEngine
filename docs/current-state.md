# Current state

The first stable release, v0.1.0, is in validation. The [changelog](../CHANGELOG.md) covers
the development build. Use [the roadmap](../agent/Roadmap.md) for milestones and
[the build guide](build.md) to reproduce a local preview.

## Implemented

| Area | Available in the preview |
|---|---|
| Platform | Windows x64, C++20 and Direct3D 12. Debug and Release include development tools. Deploy builds standalone games. |
| Editor | [Create a project](editor.md), import static assets, edit an object hierarchy, lights and terrain, then play the level. Generating a Visual Studio game solution requires the source checkout. |
| Assets | [Native scenes and products](assets.md) use stable references. [Deploy](build.md#build-a-deploy-package) packages the selected levels and dependencies into a .pak. |
| Samples | [Showcase](running-showcase.md) opens Intel Sponza in development. Its standard Deploy package includes motion_vectors and test_pbr_material. [Terrain](../samples/borealterrain/README.md) supports deformation and checkpoints. |
| Frame | [Deferred PBR](rendering.md), GPU mesh and light culling, Hi-Z occlusion, directional cascades, point shadows, mesh decals, forward translucency and HDR postprocessing. |
| Indirect lighting | [Diffuse and specular paths](rendering.md#indirect-diffuse-and-reflections) combine screen-space and scene queries with optional NRD denoising. [Auto](rendering.md#ray-tracing-backend-selection) selects inline DXR or falls back to Radeon Rays during initialization. |
| Exposure and AA | Manual EV, optional histogram metering with temporal eye adaptation, motion vectors, TAA and FXAA. |
| Diagnostics | [Render Graph, render targets, profiling and Tracy](tools.md), [PIX and RenderDoc](gpu-capture-tools.md), GPU counters and [resource checks](../engine/tests/render/README.md). |

## Validation

- The [Windows preview checks](../agent/tasks/083-windows-validation.md) describe the application
  builds, standalone launch, packaged assets, input and file compatibility. Repeat the checks
  with the approved release revision before publishing.
- [DXR validation](../agent/tasks/096-dxr-backend.md) covers query results, transform updates,
  lighting parity and fallback on the tested adapters. The [preset comparison](../agent/research/software-tracing-budget/presets.md)
  separates fixed-camera HDR comparisons from camera motion and compares both backends.
- A [fullscreen check](../agent/research/software-tracing-budget/release-pacing.md) on an RTX 3070 Ti
  Laptop GPU measured 30.00 FPS on average with the capped comparison profile at 1920 × 1080.
  It used Radeon Rays and Half tracing grids. The runs with live keyboard input had no drops
  but individual display intervals reached 42.05 ms. A separate [Medium test](../agent/research/software-tracing-budget/release-pacing.md#auto-and-the-medium-button)
  with Auto on DXR averaged 30.0017 FPS in Intel Sponza. Two of 2,039 intervals exceeded 40 ms.
- The [30 FPS target](../agent/tasks/094-30-fps.md) still requires confirmation on the intended
  RTX 3060, i7-8700K and 16 GB machine. The longer-term goal is 60 FPS.
  The [gallery](images/README.md) includes older captures.

## Known limits

- Import support varies by format and material. Levels may still pause during activation.
- The editor saves area light and fog settings. Those settings have no corresponding lighting
  or fog pass in the current renderer. Traced hit lighting currently considers the directional
  light and the first active point light.
- Near the ray interval boundary, the two tracing backends disagreed on a hit exactly at `TMax`.
  Unambiguous hits and misses agreed in the [query checks](../engine/tests/render/README.md#dxr-acceleration-structure-checks).
- Trace history takes time to settle on shaded surfaces after motion. The
  [balcony comparison](../agent/research/software-tracing-budget/presets.md#balcony-history-after-motion)
  shows the measured difference between reduced and full trace grids.
