# BorealEngine technology roadmap

Updated 2026-12-14. This proposal consolidates the attached planning and research
notes into adoption candidates. The [project roadmap](Roadmap.md) owns the
baseline milestones and the [backlog](tasks/Backlog.md) owns near-term work.
Technology choices below are open unless covered by an existing decision.

## Current baseline

The opaque G-buffer is implemented. At `8c93067`, the C++ directional
lighting path is behind a local renderer switch. The two HLSL files and
lighting-path verification are pending in [task 012](tasks/012-deferred-directional-lighting.md).
ImGui integration is visible in the working tree and its completion has not been
verified here. Finish the M3 HDR contract and M4 exposure and tone mapping.
Keep the minimal ImGui editor on its parallel track.

## Adoption order

| When | Candidate work | Evidence for proceeding |
|---|---|---|
| During M3–M6 | Shared pass contracts, capture markers, reference scenes and GPU timings; editor diagnostics | Document depth, coverage, spaces, formats, lifetime and color conversion. Establish a reproducible raster baseline. |
| First image-quality work after M4 | One directional shadow map with PCF and bias controls; gradient sky; then sky-derived diffuse lighting, depth-based AO and optional bloom or grading | Compare fixed reference captures. Add cascades when one map cannot cover the reference scene. Share the sun direction with the directional light. Add analytic sky, LUT atmosphere and specular IBL as separate models or capabilities. |
| First local lighting and screen effects | Sample depth and reconstruct position; point and spot lights through a simple light loop; GTAO, SSR with fallback, then evaluate SSGI | Validate reconstruction after resize; compare lights at known radii and angles. Profile light counts before tiling or clustering. Use a depth pyramid only when a selected consumer needs it. |
| Next reflections iteration | [Hybrid reflections with Radeon Rays](tasks/047-hybrid-reflections.md) | Fill current SSR misses with software rays, compare against an SSSR hybrid, then evaluate reflection denoising. |
| Before the first temporal effect | Motion vectors, jitter, reprojection, history ownership and resets; validate with TAA | Check static and moving geometry, camera cuts, disocclusion and resize. Record history cost before reusing it for denoising, temporal upscaling, motion blur or volumetric fog. |
| Scene scale, alongside feature work | Draw counters, CPU bounds and frustum culling; instancing and mesh LOD; small terrain. Decide forward transparency before particles, glass or water; start with height fog before froxels | Measure with a heavier scene. Use the results to prioritize Hi-Z occlusion, indirect draws, meshlets, terrain tiling or streaming. Keep visibility buffers and virtualized geometry as separate architecture candidates. |
| After the reference Hi-Z work | [Hi-Z occlusion culling](tasks/046-hiz-occlusion-culling.md) | Compare opaque submission with and without culling. Include hierarchy construction and draw preparation in the measured cost. |
| When a compatible SDK and driver are available | [D3D12 Tier 1 Work Lists](tasks/042-d3d12-work-lists.md) | Compare G-buffer submission and coverage with `ExecuteIndirect` in `intel_sponza` and `many_lights`. Extend to CSM and depth-only cubemap shadows after the first comparison. |
| When pass composition needs it | Incremental render graph | Show a concrete recurring problem in toggles, resource lifetime, transitions or pass ordering. Compare the same reference frame throughout migration. |
| Next for indirect lighting | [Stable software GI](tasks/040-cornell-gi-comparison.md#software-gi-milestone) | Measure Hybrid SSGI/RSM at 1080p in motion. Follow the recorded quality and frame-time gaps when selecting a fix or a software BVH experiment. |
| Next GI implementation | [Brixelizer GI diffuse prototype](tasks/045-brixelizer-gi.md) | Use the software GI milestone as the comparison baseline. Verify adapter support, then measure SDF updates, GI cost, memory and quality against Hybrid SSGI/RSM and Radeon Rays Software GI. |
| Parallel GI research | [Experimental Capsaicin renderer](tasks/048-capsaicin-renderer.md) | Establish an upstream GI-1.2 and path-traced reference, then evaluate an optional renderer implementation for repeatable comparisons. |
| After the software GI milestone | DXR prototype and [ReSTIR GI](tasks/040-cornell-gi-comparison.md#restir-gi-plan) | Validate hardware visibility, establish a one-bounce DXR baseline, and measure the gain from temporal and spatial resampling. |
| After ReSTIR GI | [SHaRC in DeferredRenderer](tasks/049-sharc-radiance-cache.md) | Compare cached and uncached multi-bounce lighting, then evaluate the combined ReSTIR GI and SHaRC path. |
| After ReSTIR GI | [ReSTIR PT Enhanced](tasks/050-restir-pt-enhanced.md) | Establish a multi-bounce DXR baseline and compare path resampling with ReSTIR GI, including glossy paths and temporal stability. |
| After SHaRC | [Neural Radiance Cache](tasks/051-neural-radiance-cache.md) | Compare NRC and SHaRC using the same tracing and shading path, including update cost, convergence and memory. |
| Separate game UI track | [RmlUi HUD prototype](tasks/035-rmlui-hud.md) rendered through the RHI | Verify layout, text, assets, scaling, clipping and data binding. Evaluate Figma automation after the prototype. |
| Research only | Vendor upscalers and frame generation, neural textures and radiance caching, RTX Mega Geometry and emerging DirectX features | Verify SDK availability, primary specs, feature queries, licensing, driver/GPU support and the fallback before proposing integration. |

## Incremental infrastructure prototypes

**Render graph.** Inventory the current frame, then wrap it as one graph pass
with imported resources. Split depth, G-buffer, lighting and output in order.
Validate resource transitions and capture parity at each split. Add persistent
history, optional features and diagnostics when they have a consumer. Measure
memory and scheduling pressure before aliasing or async compute.

**GI.** Establish stable diffuse GI using the software rendering path before
starting DXR. Use Hybrid SSGI/RSM as the starting point and Cycles as the
image-quality reference. Evaluate a software BVH probe cache if off-screen
lighting remains a blocker. ReSTIR GI is the next hardware GI target after
the software milestone. [Task 040](tasks/040-cornell-gi-comparison.md#software-gi-milestone)
tracks quality, integration and full pass cost. The project target remains
RTX 3060, i7-8700K and 16 GB at 1920×1080 and 60 FPS.

**Game UI and Figma.** Use RmlUi for the first HUD prototype. Use the Figma
design and exported assets to author one RML and RCSS screen. Validate layout,
fonts and C++ data binding in the engine before designing an automated export
contract. ImGui remains the editor and debug UI under the existing editor
decision.

## Decisions by first consumer

| Before | Decide |
|---|---|
| Depth sampling and first shadow map | Record the existing depth and G-buffer contract. Decide independently whether scene and shadow depth need a different convention. |
| PBR, expanded lights and sky | Material channels, light units and exposure, sky interface and which models to support. Confirm the scope of the proposed fully dynamic scene lighting, including which precomputed tables and runtime caches are acceptable. |
| First temporal effect | Velocity semantics, jitter convention, rejection rules and lifetime. |
| Render graph or DXR prototype | Resource ownership and descriptor access for the actual scope; pass and barrier ownership during migration. |
| Game UI or terrain persistence | Runtime and export boundaries for UI; level schema and placement for terrain. |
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
