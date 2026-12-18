# Prioritized development backlog

Consolidated from the Claude planning drafts dated 2026-11-22 and the repository
task index. Numbers in the source drafts identify proposals. Existing repository
task IDs retain their meaning. New entries below are proposals unless their
status is explicitly recorded elsewhere.

- **P0** is on the critical path for its stage.
- **P1** is valuable in that stage and can run alongside critical work.
- **P2** is deferred or contingent on a concrete need.

## M0–M2 — Baseline, diagnostics and test foundations

| Priority | Task | Dependency or completion check |
|---|---|---|
| P0 | Format and color-space contract (draft 024) | Document albedo, normal, depth, HDR and output formats; check existing upload and view paths. Feed M3 and M4. |
| P1 | Math tests (020), then import tests (021) | Minimal CLI test setup; known matrix, quaternion and normal cases; glTF fixture covering hierarchy, winding, normals and tangents. Pair with actionable import validation. |
| P1 | Resource lifetime tests (022) | Reuse the test setup. Exercise release and reuse after completion; keep a D3D12 validation scenario for GPU-backed behavior. Scope tests to the retirement behavior the engine supports. |
| P1 | Capture diagnostics | Reuse [009](009-renderdoc-launch.md); fill gaps in D3D12 object names and named pass markers when testing M3. PIX and [capture startup refactoring](010-capture-tool-refactor.md) are follow-ups when needed. |
| P1 | [Shader profile export](043-shader-profile-export.md) | Export DXC artifacts and static metrics per shader variant; validate on RSM Gather before attaching hardware metrics. |
| P1 | Reproducible build and launch | Check the existing build and paths first. Merge the build helper, sample preflight and CMake script audit where appropriate. Check Debug/Release, working directory independence and missing inputs. Verify settings fallback before extending settings. |
| P2 | Repository and workflow hygiene | Ignore/attributes, style examples (027), task/decision/review/devlog templates and automation, renderer review checklist. Apply where concrete friction exists. |
| P2 | [Source line length](021-line-length.md) | Bring existing first-party C++ and HLSL files within 150 characters per line. |

## M3–M4 — Rendering

| Priority | Task | Dependency or completion check |
|---|---|---|
| P0 | Directional light and linear HDR ([012](012-deferred-directional-lighting.md), L1 and first slice of L3) | Needs the format contract. Validate known diffuse reference pixels, HDR values above 1, normal maps and resize. |
| P0 | [Auto exposure and eye adaptation](032-auto-exposure.md) | Start with manual EV controls, then meter linear HDR and validate adaptation in both directions. |
| P1 | Reference scenes and measurement (L7) | Start with a fixed material/light scene in M3; add a heavier load scene for M6. Record GPU pass timing, CPU frame time and frame statistics. |
| P2 | [FidelityFX SPD for reflection depth hierarchy](044-spd-hiz-sssr.md) | Compare current SSR with hierarchical tracing. Measure pyramid generation and traversal at comparable hit quality. |
| P2 | [Hybrid reflections with Radeon Rays](047-hybrid-reflections.md) | Linear SSR and hierarchical SSSR plus software fallback implemented and measured. Continue quality validation on reflective scenes. |
| P2 | [Experimental Capsaicin renderer](048-capsaicin-renderer.md) | Compare upstream GI-1.2 and reference path tracing on matching scenes, then prototype a selectable renderer using the engine's device and resource contracts. |
| P2 | [SHaRC radiance cache](049-sharc-radiance-cache.md) | After the ReSTIR GI baseline, compare cached and uncached multi-bounce lighting in DeferredRenderer and measure quality, cache occupancy, VRAM and total frame cost. |
| P2 | [ReSTIR PT Enhanced](050-restir-pt-enhanced.md) | After ReSTIR GI, establish a multi-bounce DXR reference and evaluate PT and Enhanced resampling at matched quality and ray budgets. |
| P2 | [Neural Radiance Cache](051-neural-radiance-cache.md) | After SHaRC, compare neural and spatial radiance caching using the same multi-bounce tracing path and measure quality, adaptation time, GPU cost and VRAM. |
| P2 | Shared upscaler interface and DirectSR prototype | Define backend-neutral scene color, depth, motion vector, jitter, exposure, resolution and history-reset inputs. Include a Native AA mode for backends with verified 1:1 support. In an opt-in D3D12 prototype, enumerate DirectSR variants on the test RTX and record adapter, driver, OS, Agility SDK and variant capabilities. Test each exposed variant with equal input and output dimensions and record which ones run successfully. Compare working 1:1 variants against BorealEngine TAA at the same output resolution and camera path. Use only one temporal AA pass per run, inspect flicker and ghosting during motion, and report median and p95 GPU time for the temporal pass and full frame. Validate resize and camera cuts, keep native rendering as the fallback, and document preview and Deploy constraints. |
| P1 | Debug views and named target registry (023, L6) | Add albedo, signed normals and HDR views as consumers arrive. Centralize target names and formats when shared by passes and UI. Add depth view when depth SRV exists. |
| P2 | Local lights (L2, L4, L5) | Depth SRV and inverse-view-projection reconstruction first; check reprojection after camera movement and resize. Then point light buffer, attenuation and radius, followed by spot cones and controls. |
| P2 | Expand material and shader contracts | Decide ambient contribution, metallic–roughness data, physical light units and alpha masking before adopting them. Share HLSL definitions and validate C++/HLSL constant layouts where the passes share data. |

## M5 — Debug UI and minimal editor

| Priority | Task | Dependency or completion check |
|---|---|---|
| P0 | ImGui integration and debug shell | The external draft numbered 010 is an ImGui proposal. Use its menu layout as design input. Check Win32/D3D12 integration, descriptors, frame ordering, shutdown and input capture; verify F1 and independent Debug/View panels. |
| P0 | Scene viewport (E1), outliner and transform inspector (E3) | Check focused input, resize and selection consistency. Start selection in the outliner. Decide stable scene IDs and per-instance data before persistence. |
| P0 | Model picker and level save/load (E6, E7) | Add/remove instances with shared geometry. Version the level schema and verify object IDs and transforms after restart. |
| P1 | Viewport picking (E2) and bounds overlay (025) | Check overlaps, empty clicks and viewport coordinates after resize. Verify transformed bounds. Reuse the bounds for culling if needed. |
| P1 | Rendering, Camera and Log panel content; wireframe (026) | Needs the debug shell. Expose narrow settings and counters. Check wireframe depth/G-buffer consistency and restoring the normal view. |
| P2 | Editing extensions (E4, E5, E8) | Gizmo and snapping, undo/redo for object commands, then Play In Editor if needed. Also consider editor settings, autosave, docking, thumbnails, drag/drop, grouping, hierarchy, light gizmos and camera bookmarks. |

## Game UI

| Priority | Task | Dependency or completion check |
|---|---|---|
| P2 | [RmlUi game HUD prototype](035-rmlui-hud.md) | Render a minimal HUD through the RHI after postprocessing. Verify data updates, resize and resource lifetime. |
| P2 | [RmlUi Designer](038-rmlui-designer.md) | Preview and edit project RML and RCSS in Boreal Editor. Start with the Showcase level menu and loading overlay. |

## M6 — Integration and release readiness

| Priority | Task | Dependency or completion check |
|---|---|---|
| P0 | Integrated demo and performance run | Needs M3–M5. Open an editor-authored scene after restart and capture the full pipeline. Record frame times against the target with fixed render size and known VSync state. |
| P1 | [Visual Studio Deploy configuration](037-deploy-build.md) | Select Deploy x64 and build the staged sample directly from the solution. |
| P1 | Reproducibility and documentation | Reference image comparison with tolerance; camera/scene/quality snapshot; known limitations (028); milestone evidence (029, initiated in this roadmap); build/run README and dependency licenses before distribution. |
| P1 | [Assertion diagnostics](020-assertion-diagnostics.md) | Report failing call sites and relevant values, including D3D12 descriptor allocator state. |
| P1 | Platform diagnostics | Record adapter, driver and debug-layer state; report unsupported required capabilities clearly. Verify live objects where relevant and assess crash logs/minidumps before wider testing. |
| P2 | Optimize measured bottlenecks | Counters before frustum culling, batching or upload memory work. Assess Release symbols, CI toolchain and profiler integration when needed. |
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
| P0 for M7 | [Small heightmap terrain](033-heightmap-terrain.md) (T1–T7, T9) | Decide heightmap and chunk representation. Render grid relief, then normals and layers in the existing passes. Add culling and seam-safe LOD as needed. Add height query and editor placement, persist terrain data, and record pass timings. |
| P1 for M7 | [Level population tools](039-level-population-tools.md) | Place trees and rocks, paint foliage, then author roads and a pond in BorealTerrain. |
| P2 | Large terrain (T8) | After small terrain works, compare quadtree and simpler chunk layouts, measure memory and precision, then add tiled data or streaming if needed. Sculpting, painting, vegetation, water, procedural generation, terrain collision and caves are separate candidates. |
| P2 | Image quality | Directional shadows before cascades; IBL/skybox, SSAO after depth SRV, bloom/emissive after HDR, and TAA after motion vectors and jitter. Clustered lighting needs separate justification. |
| P2 | Rectangular area lighting | Implement direct diffuse and specular lighting for scene Area Light objects. Define intensity units and evaluate area shadows separately. Compare against a same-camera reference in `many_lights`. |
| P2 | [Volumetric light shafts](030-volumetric-light-shafts.md) | Add shadowed directional scattering to volumetric fog and validate it on village_street. |
| P2 | [HDR lens flare](031-lens-flare.md) | Validate bright-source extraction and flare composition before tone mapping. |
| P2 | Candidate: local exposure | After global auto exposure, evaluate contrast preservation in a dark room with a bright exterior in view. Check for halos and stability during camera motion. |
| P2 | Candidate: white balance adaptation | Evaluate temporal chromatic adaptation when moving between warm indoor lighting and cooler daylight. |
| P2 | Candidate: low-light desaturation | Evaluate luminance-dependent saturation in dark scenes with stable color under normal lighting. |
| P2 | Candidate: veiling glare | Evaluate a broad highlight-scattering kernel and its effect on contrast near bright sources. Reuse bloom inputs where feasible. |
| P2 | Candidate: flash afterimages | Evaluate event-driven, fading afterimages for controlled bright flashes. |
| P2 | Candidate: volumetric spotlight cones | Extend volumetric light shafts to spot lights after adding spot cones and their shadow visibility. |
| P2 | Candidate: aerial perspective | Share atmospheric parameters with the sky and composite distance haze and color shift using scene depth. |
| P2 | Candidate: local fog, steam and smoke | Reuse local density volumes or particles, with injection into volumetric fog when available. |
| P2 | Candidate: volumetric clouds and cloud shadows | Evaluate a sky volume and a transmittance map for directional lighting. |
| P2 | [Forward translucency](022-forward-translucency.md) | Validate glTF BLEND materials in a forward HDR pass using the lamp glass in village_street. |
| P2 | [CPU particles and billboard rendering](034-cpu-particles.md) | Start with chimney smoke after forward translucency and measure the CPU baseline. |
| P2 | Weighted Blended OIT for smoke and particles | After the particle baseline, compare Weighted Blended OIT with current alpha blending using the same overlapping emitters, particle seed, camera path and resolution. Check sorting pops and color or opacity differences in motion. Measure median and p95 GPU time at several particle counts, including accumulation, compositing and any baseline GPU sorting. |
| P2 | [SSAO stability and filtering](019-ssao-stability-and-filtering.md) | Compare camera motion and contact regions, then validate filtering quality and GPU cost. |
| P2 | [D3D12 Work Lists for G-buffer and shadows](042-d3d12-work-lists.md) | Capture an `ExecuteIndirect` baseline. Prototype Tier 1 G-buffer on a compatible SDK and driver before extending to shadows. |
| P2 | Engine scaling | Asset cache, compression/mips and hot reload as assets grow. Evaluate descriptor and upload reuse, asset IDs and scene reload lifetime with concrete workloads. Consider configurable input, fixed timesteps, shared pass abstractions, job systems and other architectural changes when a feature or measurement calls for them. |
