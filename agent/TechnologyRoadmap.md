# BorealEngine technology roadmap

This proposal collects candidate technologies and their evaluation criteria.
The [project roadmap](Roadmap.md) defines the baseline milestones and the
[backlog](tasks/Backlog.md) tracks near-term work.
Technology choices below are open unless covered by an existing decision.
Consult the [rendering references](RenderingReferences.md) for comparable
engine implementations and production techniques from Insomniac and Guerrilla.

## Current baseline

At `1204218`, the [frame guide](../docs/rendering.md) covers deferred PBR,
shadow maps, GPU culling, screen-space lighting, software tracing, temporal
history and output. See [GPU resources](../docs/gpu-resources.md) for the
existing queue and descriptor contracts. Use the same pass settings, fixed
camera and measurement procedure across hosts.

The [local BVH changes](../docs/rendering.md#uncommitted-ray-tracing-changes),
[editor roadmap](EditorRoadmap.md) and tasks 052–076 are uncommitted.
The [current state](../docs/current-state.md) separates these changes and
proposals from the baseline.

## Adoption order

| When | Candidate work | Evidence for proceeding |
|---|---|---|
| During M3–M6 | Shared pass contracts, reference scenes, capture markers and editor diagnostics | Verify the [documented formats](../docs/rendering.md#g-buffer-contract), lifetime and color conversion against a fresh capture. Record a reproducible raster baseline. |
| Shader infrastructure | [Shader compilation and pipeline caching](tasks/Backlog.md#shader-compilation-and-pipeline-caching) | Define source paths and permutation identity, cache DXIL, audit pipeline keys and use the [PSO Recorder](tasks/086-pso-recorder.md) to compare driver caching plus precaching against explicit native disk storage. Reuse artifacts for offline cooking and [permutation stripping](tasks/087-shader-permutation-stripping.md). Schedule background work from measured latency. |
| Image quality | Directional cascades, PCF, PCSS, sky lighting, AO and IBL are available. Candidates include analytic skies, LUT atmosphere, bloom and grading. | Compare fixed reference captures. Keep the sun and directional light aligned. Check each new model independently. |
| Local lighting and screen effects | Tiled point lights, XeGTAO, SSR, SSGI and depth pyramids are available. Spot lights remain a candidate. | Validate reconstruction after resize. Compare known radii and angles and measure light counts before further changes to light assignment. |
| Reflection quality | [Hybrid reflections with Radeon Rays](tasks/047-hybrid-reflections.md) include SSR fallback and SSSR traversal. | Compare misses, edge stability and motion with matched settings. Evaluate denoising against the current paths. |
| Temporal reuse | Motion vectors, jitter, reprojection and TAA provide a baseline. | Check static and moving geometry, cuts, disocclusion and resize. Record history cost before adding temporal upscaling, motion blur or volumetric fog. |
| Scene scale | Culling, indirect submission, forward translucency and small terrain are available. Candidates include further instancing, LOD, meshlets and height fog. | Measure heavier scenes. Evaluate terrain tiling and streaming separately. Keep visibility buffers and virtualized geometry as separate candidates. |
| Occlusion | [Hi-Z occlusion culling](tasks/046-hiz-occlusion-culling.md) has a current-frame implementation. | Compare opaque submission with and without culling. Include hierarchy construction and draw preparation in the measured cost. |
| When a compatible SDK and driver are available | [D3D12 Tier 1 Work Lists](tasks/042-d3d12-work-lists.md) | Compare G-buffer submission and coverage with `ExecuteIndirect` in `intel_sponza` and `many_lights`. Extend to CSM and depth-only cubemap shadows after the first comparison. |
| Before [v0.1.0](tasks/083-engine-release.md) | Transient resource pool and incremental Render Graph | Verify safe GPU resource reuse. Compare the same reference frame throughout migration and check pass toggles, transitions and resize. |
| Current rendering priority | [Software tracing budget](research/software-tracing-budget/research.md) | Verify [1080p at 30 FPS](tasks/094-30-fps.md) with two-hit reduced-resolution transport. Validate motion, HDR stability and presentation intervals before [preset calibration](tasks/095-graphics-presets.md). |
| Next for indirect lighting | [Stable software GI](tasks/040-cornell-gi-comparison.md#software-gi-milestone) | Compare SSGI, Software GI Pixel Rays and SSGI + Software GI at 1080p in motion. Record the BVH mode and include build, traversal and filtering costs. |
| Surface shading in progress | [Deferred decals and ray hit materials](tasks/093-deferred-decals.md) | Base color shares one world grid across Deferred Decals, Software GI and Software Specular. Compare Sponza with Cycles and validate off-screen reflections and bounced light against matched references. Start performance work once visual quality is close to the reference. |
| Deferred experiment | [Brixelizer GI diffuse prototype](tasks/045-brixelizer-gi.md) | Treat this as a separate prototype. The runtime sky path uses Radeon Rays. Verify adapter support and measure SDF updates, GI cost, memory and quality against SSGI + Software GI and standalone Pixel Rays. |
| Parallel GI research | [Experimental Capsaicin renderer](tasks/048-capsaicin-renderer.md) | Establish an upstream GI-1.2 and path-traced reference, then evaluate an optional renderer implementation for repeatable comparisons. |
| After software optimization | [Project and pass polish](Roadmap.md#current-rendering-priorities) | Review image quality, settings, resource use, pass diagnostics, documentation and packaged startup. |
| Before v0.1.0, after polish | [DXR backend](tasks/083-engine-release.md#hardware-ray-tracing) | Verify BLAS/TLAS updates and both query types. Compare diffuse and specular results with software tracing. Check fallback on unsupported devices. |
| After stable v0.1.0 | [ReSTIR GI](tasks/040-cornell-gi-comparison.md#restir-gi-plan) | Measure temporal and spatial reuse against the shipped DXR baseline, including visibility and denoising. |
| After ReSTIR GI | [SHaRC in DeferredRenderer](tasks/049-sharc-radiance-cache.md) | Compare cached and uncached multi-bounce lighting, then evaluate the combined ReSTIR GI and SHaRC path. |
| After ReSTIR GI | [ReSTIR PT Enhanced](tasks/050-restir-pt-enhanced.md) | Establish a multi-bounce DXR baseline and compare path resampling with ReSTIR GI, including glossy paths and temporal stability. |
| After stable v0.1.0 and the SHaRC comparison baseline | [Neural Radiance Cache](tasks/051-neural-radiance-cache.md) | Compare NRC and SHaRC using the same tracing and shading path, including update cost, convergence and memory. |
| Parallel GI benchmark | [LedGiShow in BorealShowcase](tasks/052-led-gi-showcase-scene.md) | Compare dynamic emissive lighting and moving occluders with a fixed animation and camera path. |
| Parallel editor tools | [Render controls](tasks/061-editor-render-settings.md), [bookmarks](tasks/063-editor-camera-bookmarks.md) and [comparison runs](tasks/064-editor-render-comparison.md) | Establish an A/A baseline in Cornell Box before comparing algorithms. Add [sequence playback](tasks/070-editor-sequencer.md) for motion tests. |
| Outdoor environment foundations (M7) | [Shared wind](tasks/084-shared-wind.md), [procedural grass, foliage transmission, Hex-Tiling and dynamic wetness](tasks/Backlog.md#natural-environments-and-weather) | Reuse the current terrain and instancing paths. Verify wind deformation across geometry passes, motion vectors and editor persistence. Check mesh shader support before selecting the procedural grass path. |
| Outdoor environment extensions | [Dynamic sky, water, clouds, aurora, caustics, snow, glints, erosion, dunes and sparse fluids](tasks/Backlog.md#natural-environments-and-weather) | Build on the sky, pond, particle and terrain baselines. Evaluate each effect separately with moving reference views and recorded GPU, CPU and memory costs. |
| Outdoor authoring (E8/M7) | [Environment Editor](tasks/088-environment-editor.md), [Weather Editor](tasks/089-weather-editor.md), [Foliage Editor](tasks/090-foliage-editor.md), [Vegetation Assets](tasks/091-vegetation-asset-editor.md) and [Biome Editor](tasks/092-biome-editor.md) | Drive the same supported environment settings in the viewport and packaged runtime. Persist portable assets, verify seed-based placement after terrain edits and retain manual overrides; profile effects with fixed settings and camera/time. |
| Scalable animated vegetation after the M7 baseline | [Hierarchical animation, geometry and animation LOD, GPU-driven forest rendering](tasks/085-scalable-vegetation.md) | Compare fixed layouts with matched canopy coverage, wind and camera motion. Measure LOD transitions, overdraw, geometry passes, animation cost and memory. |
| Conditional outdoor rendering research | [GPU Work Graph tree generation, distant voxel proxies, tetrahedral-cage ray tracing and RTX Mega Geometry forest techniques](tasks/Backlog.md#natural-environments-and-weather) | Verify the required GPU and API features individually. Establish a foliage and terrain tracing baseline before comparing animated acceleration structures. |
| Separate game UI track | [RmlUi HUD prototype](tasks/035-rmlui-hud.md) building on the Showcase level overlay | Verify layout, text, assets, scaling, clipping and data binding. Evaluate Figma automation after the prototype. |
| Research only | Vendor upscalers and frame generation, neural textures and radiance caching, RTX Mega Geometry and emerging DirectX features | Verify SDK availability, primary specs, feature queries, licensing, driver/GPU support and the fallback before proposing integration. |

## Incremental infrastructure prototypes

**Render graph.** The [frame graph](../docs/rendering.md#frame-graph)
schedules the deferred frame. Split composite groups as their private
resources become graph-visible. Verify transitions, diagnostics and capture
parity at each split. Measure memory and scheduling pressure before heap
aliasing or async compute.

**GI.** Preserve the software Pixel Rays and hybrid SSGI paths as references and fallbacks.
Use Cycles for image comparisons. Introduce DXR behind the same hit and visibility contracts
after pass polish. Keep ReSTIR GI and NRC in the [post-release plan](Roadmap.md#current-rendering-priorities).
[Task 040](tasks/040-cornell-gi-comparison.md#software-gi-milestone) tracks quality, integration
and full pass cost. The project target remains
RTX 3060, i7-8700K and 16 GB at 1920×1080 and 60 FPS.

**Game UI and Figma.** Extend the RmlUi experience from the [Showcase
level menu](../docs/level-transitions.md) to a HUD prototype. Use the Figma
design and exported assets to author one RML and RCSS screen. Validate layout,
fonts and C++ data binding in the engine before designing an automated export
contract. ImGui remains the editor and debug UI under the existing editor
decision.

## Decisions by first consumer

| Consumer | Decisions to verify or revisit |
|---|---|
| Depth sampling and shadow maps | Verify the existing depth and G-buffer contract. Decide independently whether scene and shadow depth need a different convention. |
| PBR, expanded lights and sky | Material channels, light units and exposure, sky interface and which models to support. Confirm the scope of the proposed fully dynamic scene lighting, including which precomputed tables and runtime caches are acceptable. |
| New temporal effects | Check velocity semantics, jitter convention, rejection rules and history lifetime against TAA. |
| Render graph or DXR prototype | Resource ownership and descriptor access for the actual scope; pass and barrier ownership during migration. |
| Game UI or terrain extensions | Verify runtime and export boundaries for UI and compatibility with the saved terrain schema. |
| Any vendor SDK | Target support, license, dependency cost and fallback. |

Use fixed camera, scene, settings and hardware for comparisons. Record CPU
and GPU frame times, GPU time by pass, memory where relevant, and image
limitations. The 16.67 ms target applies to the whole frame. Assign pass
budgets after measuring the baseline.

## Source drafts

The planning inputs are `TechnologyRoadmap.md`, `PlanningSummary.md`,
`PendingDecisions.md`, `LightsPlan.md`, `ShadowPlan.md`, `SkyPlan.md`,
`ScreenEffectsPlan.md`, `RenderFeaturesPlan.md`, `UiPlan.md`, and the
two Russian-language DXR and Render Graph plans. Research inputs are
`temporal-infrastructure.md`, `global-illumination.md`,
`ui-runtime-options.md`, `figma-ui-export.md`,
`nvidia-rtx-neural-and-mega-geometry.md`, and their attached research index.
Vendor and performance claims in those drafts require primary-source or
runtime verification before adoption.
