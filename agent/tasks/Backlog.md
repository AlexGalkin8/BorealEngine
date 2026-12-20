# Prioritized development backlog

Consolidated from the Claude planning drafts dated 2026-11-22 and the repository
[task index](README.md). Draft numbers identify proposals and can overlap
repository task IDs. Linked task reports record the work and verification
completed so far. The checks below include follow-up work on existing features.
The [editor roadmap](../EditorRoadmap.md) and tasks 052–076 are **uncommitted
plans** in the working tree based on `1204218`.

- **P0** is on the critical path for its stage.
- **P1** is valuable in that stage and can run alongside critical work.
- **P2** is deferred or contingent on a concrete need.

## M0–M2 — Baseline, diagnostics and test foundations

| Priority | Task | Dependency or completion check |
|---|---|---|
| P0 | Format and color-space contract (draft 024) | Check uploads, views, shader reads and output conversion against the [deferred formats](../../engine/source/render/source/deferredrenderformats.hpp). Cover all seven G-buffer targets, depth and linear HDR. |
| P1 | Math tests (draft 020), then import tests (draft 021) | Exercise matrix, quaternion and normal cases from the command line. Add a glTF fixture covering hierarchy, winding, normals and tangents. Pair with actionable import validation. |
| P1 | Resource lifetime tests (draft 022) | Extend the [render tests](../../engine/tests/render/README.md) with release and reuse after GPU completion. Keep a D3D12 validation scenario for the supported retirement paths. |
| P1 | Capture diagnostics | Check resource names and pass markers in [PIX and RenderDoc](../../docs/gpu-capture-tools.md). Preserve [009](009-renderdoc-launch.md) coverage when completing the [startup refactor](010-capture-tool-refactor.md). |
| P1 | [Shader profile export](043-shader-profile-export.md) | Export DXC artifacts and static metrics per shader variant; validate on RSM Gather before attaching hardware metrics. |
| P1 | Reproducible build and launch | Check the [build](../../docs/build.md) and [launch examples](../../docs/command-line.md) from unrelated working directories. Test missing inputs and settings fallback in Debug and Release. Combine build helper, sample preflight and CMake script checks where appropriate. |
| P2 | Repository and workflow hygiene | Ignore/attributes, style examples (027), task/decision/review/devlog templates and automation, renderer review checklist. Apply where concrete friction exists. |
| P2 | [Source line length](021-line-length.md) | Bring existing first-party C++ and HLSL files within 150 characters per line. |

## M3–M4 — Rendering

| Priority | Task | Dependency or completion check |
|---|---|---|
| P0 | Directional light and linear HDR ([012](012-deferred-directional-lighting.md), L1 and first slice of L3) | Retain the original readback cases as regression checks. Recheck reference pixels, HDR values above 1, normal maps and resize with the current PBR inputs. |
| P0 | [Auto exposure and eye adaptation](032-auto-exposure.md) | Build on the Sponza adaptation checks. Verify scene changes and bright-source rejection, compare with manual exposure and record 1080p GPU timings. |
| P1 | Reference scenes and measurement (L7) | Use the [Cornell comparison](040-cornell-gi-comparison.md) and heavier scenes such as `intel_sponza` and `many_lights`. Record camera, settings, GPU pass times, CPU frame time and frame statistics. |
| P1 | [LedGiShow benchmark scene](052-led-gi-showcase-scene.md) | Import the arena and animate emissive panels for reproducible GI comparisons, alongside Cornell Box and Intel Sponza. |
| P2 | [FidelityFX SPD for reflection depth hierarchy](044-spd-hiz-sssr.md) | Compare the existing depth pyramid with SPD using the same hierarchical SSSR traversal. Measure generation and traversal separately at comparable hit quality. |
| P2 | [Hybrid reflections with Radeon Rays](047-hybrid-reflections.md) | Linear SSR and hierarchical SSSR plus software fallback implemented and measured. Continue quality validation on reflective scenes. |
| P2 | [Experimental Capsaicin renderer](048-capsaicin-renderer.md) | Compare upstream GI-1.2 and reference path tracing on matching scenes, then prototype a selectable renderer using the engine's device and resource contracts. |
| P2 | [SHaRC radiance cache](049-sharc-radiance-cache.md) | After the ReSTIR GI baseline, compare cached and uncached multi-bounce lighting in DeferredRenderer and measure quality, cache occupancy, VRAM and total frame cost. |
| P2 | [ReSTIR PT Enhanced](050-restir-pt-enhanced.md) | After ReSTIR GI, establish a multi-bounce DXR reference and evaluate PT and Enhanced resampling at matched quality and ray budgets. |
| P2 | [Neural Radiance Cache](051-neural-radiance-cache.md) | After SHaRC, compare neural and spatial radiance caching using the same multi-bounce tracing path and measure quality, adaptation time, GPU cost and VRAM. |
| P2 | Shared upscaler interface and DirectSR prototype | Define backend-neutral scene color, depth, motion vector, jitter, exposure, resolution and history-reset inputs. Include a Native AA mode for backends with verified 1:1 support. In an opt-in D3D12 prototype, enumerate DirectSR variants on the test RTX and record adapter, driver, OS, Agility SDK and variant capabilities. Test each exposed variant with equal input and output dimensions and record which ones run successfully. Compare working 1:1 variants against BorealEngine TAA at the same output resolution and camera path. Use only one temporal AA pass per run, inspect flicker and ghosting during motion, and report median and p95 GPU time for the temporal pass and full frame. Validate resize and camera cuts, keep native rendering as the fallback, and document preview and Deploy constraints. |
| P1 | Debug views and named target registry (draft 023, L6) | Reconcile target names and formats across the existing albedo, normals and HDR views and [Pass Map previews](../../docs/tools.md#frame-inspection), including depth. |
| P2 | Local lights (L2, L4, L5) | Recheck depth reconstruction, point light radius, attenuation, tile masks and shadows after camera movement and resize. Extend the existing point light path with spot cones and controls. |
| P2 | Expand material and shader contracts | Validate shared C++ and HLSL layouts across metallic–roughness, emissive, alpha mask and blend paths. Document ambient contribution and decide physical light units. |

## M5 — Debug UI and minimal editor

The [editor roadmap](../EditorRoadmap.md) replaces the original draft E labels.
The existing workspace includes viewport picking, an Outliner, transform
gizmos, translation snap, partial undo, save/load, Play and packaging.
The tasks below extend that baseline. Start 053 and 057 independently.
The read-only part of 059, render controls and bookmarks can start alongside them.

| Priority | Tasks | First usable result |
|---|---|---|
| P0 | E1 · Edit history and recovery ([053](053-editor-edit-history.md), [054](054-editor-save-recovery.md)) | Undo exposure independently of a transform and recover a dirty level after interruption. |
| P0 | E2 · Object manipulation ([055](055-editor-object-identity.md), [056](056-editor-multi-selection.md)) | Duplicate an object with a new ID, then edit or paste a group as one command. |
| P0 | E3 · Import, validation and Content Browser ([057](057-editor-asset-validation.md), [058](058-editor-content-browser.md)) | Repair a missing startup asset and flag unsupported packaging dependencies. |
| P0 | E4 · [059 Material inspector](059-editor-materials.md) | Edit emission on one instance and retain shared source materials. |
| P1 | E5 · Render controls and diagnostics ([061](061-editor-render-settings.md), [062](062-editor-diagnostics.md)) | Share pass settings with Showcase and surface failed shader reloads. |
| P1 | E6 · Camera and comparison ([063](063-editor-camera-bookmarks.md), [064](064-editor-render-comparison.md)) | Recall a 1080p view and export matched Release measurements for [040](040-cornell-gi-comparison.md). |
| P1 | E6 · Pixel inspection and debug views ([065](065-editor-pixel-inspector.md), [066](066-editor-debug-views.md)) | Check a pixel against RenderDoc and inspect wireframe, bounds and rendering costs. |
| P1 | E7–E8 · Blockout, lighting and terrain ([067](067-editor-blockout.md), [068](068-editor-lighting.md), [069](069-editor-terrain-layers.md)) | Author a room, place objects and lights on surfaces, then assign terrain cover without hand-editing JSON. |
| P2 | E4 · [060 Model and texture viewers](060-editor-asset-viewers.md) | Inspect an asset and its mip levels without mutating the open scene. |
| P2 | E9 · [070 Sequencer](070-editor-sequencer.md) | Bring forward only the Lite playback needed for [052](052-led-gi-showcase-scene.md). |
| P2 | E10 · Play, workspace and project settings ([071](071-editor-play-controls.md), [072](072-editor-workspace.md), [076](076-editor-project-settings.md)) | Step a simulation, restore a personal layout and run the selected game's level. |
| P2 | E10 · Prefabs, material graphs and asset audit ([073](073-editor-prefabs.md), [074](074-editor-material-graph.md), [075](075-editor-asset-audit.md)) | Reuse groups, validate a PBR graph and trace asset costs. The UI Designer is tracked under Game UI. |

## Game UI

| Priority | Task | Dependency or completion check |
|---|---|---|
| P2 | [RmlUi game HUD prototype](035-rmlui-hud.md) | Use the [Showcase menu and transition overlay](../../docs/level-transitions.md) to verify data updates, resize and resource lifetime. Extend the prototype to gameplay HUD data. |
| P2 | [RmlUi Designer](038-rmlui-designer.md) | Preview and edit project RML and RCSS in Boreal Editor. Start with the Showcase level menu and loading overlay. |

## M6 — Integration and release readiness

| Priority | Task | Dependency or completion check |
|---|---|---|
| P0 | Integrated demo and performance run | Needs M3–M5. Open an editor-authored scene after restart and capture the full pipeline. Record frame times against the target with fixed render size and known VSync state. |
| P1 | [Visual Studio Deploy configuration](037-deploy-build.md) | Validate the [staged Showcase package](../../docs/build.md#build-a-deploy-package) on a separate machine without Visual Studio. |
| P1 | Reproducibility and documentation | Reference image comparison with tolerance; camera/scene/quality snapshot; known limitations (028); milestone evidence (029, initiated in this roadmap); build/run README and dependency licenses before distribution. |
| P1 | [Assertion diagnostics](020-assertion-diagnostics.md) | Retain call-site and allocator-state diagnostics when changing D3D12 descriptor allocation. |
| P1 | Platform diagnostics | Record adapter, driver and debug-layer state; report unsupported required capabilities clearly. Verify live objects where relevant and assess crash logs/minidumps before wider testing. |
| P2 | Optimize measured bottlenecks | Use [RHI counters, frame inspection and Tracy](../../docs/tools.md) to locate costs in culling, batching or uploads. Assess Release symbols and CI toolchain support where needed. |
| P2 | D3D12 Variable Rate Shading (VRS) | Query VRS tier and supported rates on the target RTX. Compare 1×1 against 2×2 on one measured pixel-shader-bound graphics pass with identical scene, resolution, and camera path. Check edges, material detail and temporal artifacts, and record median and p95 GPU time for the pass and full frame. If the coarse-rate test shows a useful gain and Tier 2 is supported, evaluate a shading-rate image that preserves 1×1 in sensitive regions and include its generation cost. Keep 1×1 as the baseline and fallback. |
| P2 | FidelityFX Parallel Sort | Prototype AMD's GPU radix sort for the existing opaque mesh depth-sort workload. Use the same depth-key ordering and instance-index payload as the current tiled sort, and preserve draw-group boundaries. Check empty and partial batches, duplicate keys, key/payload integrity and rendered coverage. At several visible-instance counts, compare median and p95 GPU time including key generation, sorting and any output repack, plus peak scratch use. Record the crossover point, if any, before choosing a replacement. |
| P2 | Cascaded shadow tile caching | In `intel_sponza`, prototype reusing the entire nearest cascade tile with a persistent atlas and selective clears. Invalidate on changes to the light-space projection or caster depth coverage, and account for newly visible receivers if receiver-aware culling is enabled. Compare resolved shadows, cache hit rate, and median and p95 GPU time against a full redraw with a static camera, a camera move, and a moving caster. Evaluate dirty-page updates only if whole-tile reuse shows a measurable net gain. |
| P2 | [Hi-Z occlusion culling](046-hiz-occlusion-culling.md) | Current-frame prototype enabled. Validate moving occluders, camera cuts and net GPU cost on larger occlusion-heavy scenes. |
| P2 | Shader Model 6.10 GPU culling experiment | Query the highest shader model on the test RTX and verify that a `cs_6_10` pipeline using group-wave intrinsics can be created. Record adapter, driver, Agility SDK and DXC versions. On a fixed scene and camera path, compare group-level compaction with the current `cs_6_6` path. Verify equivalent visible instance sets and indirect draw contents, preserve any required draw ordering, and record median and p95 GPU times. Keep `cs_6_6` as the baseline and fallback. |
| P2 | [Reduce build times](036-build-time-optimization.md) | Measure full and incremental MSBuild scenarios, then optimize the measured bottleneck. |
| P2 | GPU Timeline CopyDescriptors | On a fixed scene, record CPU descriptor-copy time, command-recording time, copy calls and descriptor counts, table cache hits and misses, and peak shader-visible heap use. If copying is a measured bottleneck, compare the current path with batched CPU copies and batched GPU range copies on a Resource Binding Tier 4 adapter. Hold the workload and bindings constant, verify output with D3D12 validation, and include descriptor heap barrier cost, total CPU/GPU frame time and heap use in the comparison. Keep the CPU path as the fallback. |
| P2 | DirectStorage + GDeflate | Profile a Deploy level transition first. If asset I/O or decompression is a material cost, prototype queued reads and GPU decompression for cooked BC textures on one heavy scene. Compare time from the transition request to the first rendered frame using identical assets, and retain the existing loading path as a fallback. |

## M7 and later — Extensions

| Priority | Task | Dependency or completion check |
|---|---|---|
| P0 for M7 | [Small heightmap terrain](033-heightmap-terrain.md) | Creation, sculpting and coverage are implemented. Check a reference slope and measure GPU costs before extending culling or LOD. |
| P1 for M7 | [Level population tools](039-level-population-tools.md) | Terrain placement and grass painting are implemented. Continue with road splines, [mesh placement](067-editor-blockout.md) and [terrain layers](069-editor-terrain-layers.md). |
| P2 | Large terrain (T8) | Deferred. Keep the small terrain, sculpting and grass brush as the baseline. If scope expands, compare quadtree and simpler chunk layouts, measure memory and precision, then consider streaming. Water, procedural generation, terrain collision and caves remain separate candidates. |
| P2 | Image quality | Recheck cascaded shadows, sky and IBL, ambient occlusion and TAA in motion. Evaluate bloom against emissive HDR content if introduced. Clustered lighting needs separate justification. |
| P2 | Rectangular area lighting | Implement direct diffuse and specular lighting for scene Area Light objects. Define intensity units and evaluate area shadows separately. Compare against a same-camera reference in `many_lights`. |
| P2 | [Volumetric light shafts](030-volumetric-light-shafts.md) | Introduce a volumetric fog pass with shadowed directional scattering before forward translucency. Validate it on `village_street`. |
| P2 | [HDR lens flare](031-lens-flare.md) | Define the HDR insertion point, then validate bright-source extraction and flare composition before tone mapping. Bloom and flare scaffolds were removed. |
| P2 | Candidate: local exposure | After global auto exposure, evaluate contrast preservation in a dark room with a bright exterior in view. Check for halos and stability during camera motion. |
| P2 | Candidate: white balance adaptation | Evaluate temporal chromatic adaptation when moving between warm indoor lighting and cooler daylight. |
| P2 | Candidate: low-light desaturation | Evaluate luminance-dependent saturation in dark scenes with stable color under normal lighting. |
| P2 | Candidate: veiling glare | Evaluate a broad highlight-scattering kernel and its effect on contrast near bright sources. Reuse bloom inputs where feasible. |
| P2 | Candidate: flash afterimages | Evaluate event-driven, fading afterimages for controlled bright flashes. |
| P2 | Candidate: volumetric spotlight cones | Extend volumetric light shafts to spot lights after adding spot cones and their shadow visibility. |
| P2 | Candidate: aerial perspective | Share atmospheric parameters with the sky and composite distance haze and color shift using scene depth. |
| P2 | Candidate: local fog, steam and smoke | Reuse local density volumes or particles, with injection into volumetric fog when available. |
| P2 | Candidate: volumetric clouds and cloud shadows | Evaluate a sky volume and a transmittance map for directional lighting. |
| P2 | [Forward translucency](022-forward-translucency.md) | Retain the `village_street` lamp glass readback case. Check overlapping BLEND surfaces and sorting during camera movement. |
| P2 | [CPU particles and billboard rendering](034-cpu-particles.md) | Start with chimney smoke using the existing forward translucency path and measure the CPU baseline. |
| P2 | Weighted Blended OIT for smoke and particles | After the particle baseline, compare Weighted Blended OIT with current alpha blending using the same overlapping emitters, particle seed, camera path and resolution. Check sorting pops and color or opacity differences in motion. Measure median and p95 GPU time at several particle counts, including accumulation, compositing and any baseline GPU sorting. |
| P2 | [SSAO stability and filtering](019-ssao-stability-and-filtering.md) | Compare raster and compute SSAO with XeGTAO on the same camera path. Check motion, contact regions, filtering quality and GPU cost. |
| P2 | [D3D12 Work Lists for G-buffer and shadows](042-d3d12-work-lists.md) | Capture an `ExecuteIndirect` baseline. Prototype Tier 1 G-buffer on a compatible SDK and driver before extending to shadows. |
| P2 | Engine scaling | Measure texture cache, compression, mip generation, shader reload and job scheduling as assets grow. Evaluate descriptor and upload reuse, asset IDs and scene reload lifetime with concrete workloads. Consider configurable input, fixed timesteps or shared pass abstractions when a feature or measurement calls for them. |
