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
| P1 | [Shader profile export](043-shader-profile-export.md) | Export DXC artifacts and static metrics per shader variant. Reuse the shader registration and artifact-cache contracts below. |
| P1 | Reproducible build and launch | Check the [build](../../docs/build.md) and [launch examples](../../docs/command-line.md) from unrelated working directories. Test missing inputs and settings fallback in Debug and Release. Combine build helper, sample preflight and CMake script checks where appropriate. |
| P2 | Repository and workflow hygiene | Ignore/attributes, style examples (027), task/decision/review/devlog templates and automation, renderer review checklist. Apply where concrete friction exists. |
| P2 | [Source line length](021-line-length.md) | Bring existing first-party C++ and HLSL files within 150 characters per line. |

### Shader compilation and pipeline caching

The existing DXC compiler, in-process PSO cache and Hot Reload are the
starting point. Establish reliable inputs and identities before introducing
persistent caches. Measure cold/warm startup, first use of optional effects,
shader-edit latency, DXC and driver PSO creation time separately.

| Priority | Task | Dependency or completion check |
|---|---|---|
| P1 | [077 — Shader source paths and layout](077-shader-source-paths.md) | Define engine, project and vendor shader roots, explicit include resolution, logical shader names, dependency tracking and portable staging. Verify the same shader in Editor, samples and generated games. |
| P1 | [078 — Shader registration and permutations](078-shader-permutations.md) | Build on 077. Introduce typed permutation dimensions, per-stage entry points/profiles, deterministic IDs, supported-combination rules and migration of existing define-based variants. |
| P1 | [079 — Shader bytecode cache](079-shader-bytecode-cache.md) | Build on 077 and 078. Share memory and disk DXIL artifacts, invalidate by source and include contents plus compiler inputs, and measure hits, misses and compilation time. |
| P1 | [080 — PSO caching evaluation](080-pso-cache.md) | Audit the in-process keys and creation latency first. After the initial 086 replay, compare driver-only on-demand and precache modes against explicit D3D12 disk storage with the same coverage. Retain native storage if measured benefit justifies it. |
| P1 | [086 — PSO Recorder and replay](086-pso-recorder.md) | After the first key and diagnostic steps in 080, capture portable graphics/compute PSO descriptions, merge scene traces and explicitly required PSOs, then replay at loading time for the cache comparison. |
| P1 for M6 | [082 — Offline shader cooking and Deploy](082-offline-shader-cooking.md) | Reuse 077–079 and existing Deploy packaging. Package required DXIL variants with a manifest and create target-native PSOs from them. Verify successful launch without first-party HLSL or a runtime compiler where dependencies permit. |
| P1 for M6 | [087 — Shader permutation stripping](087-shader-permutation-stripping.md) | After the complete supported-variant cook in 082, strip unused build-time variants conservatively, retaining required runtime switches and fallback paths. Measure cook time, package size and visual parity. |
| P2 | [081 — Background compilation and PSO precaching](081-shader-compilation-scheduling.md) | After the 080 comparison and 086 initial replay, use measured bottlenecks to prioritize bounded scheduling, Hot Reload publication and predictive/asynchronous warm-up. |

The artifact contract also supports [043](043-shader-profile-export.md)
and [062](062-editor-diagnostics.md). Coordinate offline cooking with
[036](036-build-time-optimization.md) so no-change and incremental builds
avoid unnecessary shader work. Tasks 081 and 082 can progress independently.

## M3–M4 — Rendering

| Priority | Task | Dependency or completion check |
|---|---|---|
| P0 | [094 — Sustain 30 FPS](094-30-fps.md) | The Half profile met the uncapped target on the laptop. Repeat the presentation tests on the final revision and desktop target. Keep the longer-term 60 FPS target. |
| P1 | [095 — Calibrate graphics presets](095-graphics-presets.md) | The [comparison](../research/software-tracing-budget/presets.md) favors Quarter with PCF for Low and Half for Medium. Verify selection, Custom, persistence and transitions on the final revision. |
| P0 | [Project and pass polish](083-engine-release.md#project-and-pass-polish) | Initial regression complete. Repeat lighting, resize, scene changes, Editor, Showcase and packaging checks on the release candidate. |
| P0 | [096 — DXR backend](096-dxr-backend.md) | Refit, memory, stable bounce sampling, fallback and [preview startup](083-windows-validation.md) checked on the laptop. Select the backend policy and verify on the release hardware. |
| P0 | Directional light and linear HDR ([012](012-deferred-directional-lighting.md), L1 and first slice of L3) | Retain the original readback cases as regression checks. Recheck reference pixels, HDR values above 1, normal maps and resize with the current PBR inputs. |
| P0 | [Auto exposure and eye adaptation](032-auto-exposure.md) | Build on the Sponza adaptation checks. Verify scene changes and bright-source rejection, compare with manual exposure and record 1080p GPU timings. |
| P1 | Reference scenes and measurement (L7) | Use the [Cornell comparison](040-cornell-gi-comparison.md) and heavier scenes such as `intel_sponza` and `many_lights`. Record camera, settings, GPU pass times, CPU frame time and frame statistics. |
| P1 | [LedGiShow benchmark scene](052-led-gi-showcase-scene.md) | Import the arena and animate emissive panels for reproducible GI comparisons, alongside Cornell Box and Intel Sponza. |
| P2 | [FidelityFX SPD for reflection depth hierarchy](044-spd-hiz-sssr.md) | Compare the existing depth pyramid with SPD using the same hierarchical SSSR traversal. Measure generation and traversal separately at comparable hit quality. |
| P2 | [Hybrid reflections with Radeon Rays](047-hybrid-reflections.md) | Linear SSR and hierarchical SSSR plus software fallback implemented and measured. Continue quality validation on reflective scenes. |
| P2 | [Experimental Capsaicin renderer](048-capsaicin-renderer.md) | Compare upstream GI-1.2 and reference path tracing on matching scenes, then prototype a selectable renderer using the engine's device and resource contracts. |
| P2 | [ReSTIR GI](040-cornell-gi-comparison.md#restir-gi-plan) | After stable v0.1.0, compare reservoir reuse with the released DXR baseline. |
| P2 | [SHaRC radiance cache](049-sharc-radiance-cache.md) | After the ReSTIR GI baseline, compare cached and uncached multi-bounce lighting in DeferredRenderer and measure quality, cache occupancy, VRAM and total frame cost. |
| P2 | [ReSTIR PT Enhanced](050-restir-pt-enhanced.md) | After ReSTIR GI, establish a multi-bounce DXR reference and evaluate PT and Enhanced resampling at matched quality and ray budgets. |
| P2 | [Neural Radiance Cache](051-neural-radiance-cache.md) | After SHaRC, compare neural and spatial radiance caching using the same multi-bounce tracing path and measure quality, adaptation time, GPU cost and VRAM. |
| P2 | Shared upscaler interface and DirectSR prototype | Define backend-neutral scene color, depth, motion vector, jitter, exposure, resolution and history-reset inputs. Include a Native AA mode for backends with verified 1:1 support. In an opt-in D3D12 prototype, enumerate DirectSR variants on the test RTX and record adapter, driver, OS, Agility SDK and variant capabilities. Test each exposed variant with equal input and output dimensions and record which ones run successfully. Compare working 1:1 variants against BorealEngine TAA at the same output resolution and camera path. Use only one temporal AA pass per run, inspect flicker and ghosting during motion, and report median and p95 GPU time for the temporal pass and full frame. Validate resize and camera cuts, keep native rendering as the fallback, and document preview and Deploy constraints. |
| P1 | Debug views and named target registry (draft 023, L6) | Reconcile target names and formats across the existing albedo, normals and HDR views and [Pass Map previews](../../docs/tools.md#frame-inspection), including depth. |
| P2 | Local lights (L2, L4, L5) | Recheck depth reconstruction, point light radius, attenuation, tile masks and shadows after camera movement and resize. Extend the existing point light path with spot cones and controls. |
| P2 | Expand material and shader contracts | Validate shared C++ and HLSL layouts across metallic–roughness, emissive, alpha mask and blend paths. Document ambient contribution and decide physical light units. |

## M5 — Debug UI and minimal editor

See the [Editor UX and reliability checklist](../EditorRoadmap.md#editor-ux-and-reliability)
for panel priorities, shared icons, editing safety and the release sequence.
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
| P1 | E8 · [088 Environment Editor and Environment Assets](088-environment-editor.md) | Unify current environment controls in a dedicated window with reusable assets and daily time preview. Add atmosphere, clouds and wind tabs as their runtime paths become available. |
| P1 | E8 · [090 Foliage Editor](090-foliage-editor.md) and [091 Vegetation Asset Editor](091-vegetation-asset-editor.md) | Extend the current brush and the 069 multi-layer model. Reuse imported species assets; exercise placement filters, region fill, exclusions, manual overrides, terrain grounding and live wind preview. |
| P2 | E8 · [089 Weather Presets and Weather Map Editor](089-weather-editor.md) | Extend the Environment Editor with configurable transitions and paintable regional weather data after the initial environment asset workflow. |
| P2 | E8 · [092 Biome Editor](092-biome-editor.md) | Define a seeded multi-species biome region and regenerate affected areas while preserving manually added, moved and removed plants. Depends on 090/091. |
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
| P0 | [Boreal Engine v0.1.0](083-engine-release.md) | Complete project polish and validate DXR and software tracing. Verify compatibility, clean builds and scene regressions before tagging. |
| P0 | Integrated demo and performance run | Needs M3–M5. Open an editor-authored scene after restart and capture the full pipeline. Record frame times against the target with fixed render size and known VSync state. |
| P1 | [Visual Studio Deploy configuration](037-deploy-build.md) | Validate the [staged Showcase package](../../docs/build.md#build-a-deploy-package) on a separate machine without Visual Studio. |
| P1 | Reproducibility and documentation | Reference image comparison with tolerance; camera/scene/quality snapshot; known limitations (028); milestone evidence (029, initiated in this roadmap); build/run README and dependency licenses before distribution. |
| P1 | [Assertion diagnostics](020-assertion-diagnostics.md) | Retain call-site and allocator-state diagnostics when changing D3D12 descriptor allocation. |
| P1 | Platform diagnostics | Record adapter, driver and debug-layer state; report unsupported required capabilities clearly. Verify live objects where relevant and assess crash logs/minidumps before wider testing. |
| P2 | Optimize measured bottlenecks | Use [Render Device counters, frame inspection and Tracy](../../docs/tools.md) to locate costs in culling, batching or uploads. Assess Release symbols and CI toolchain support where needed. |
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
| P2 | [Forward translucency](022-forward-translucency.md) | Retain the `village_street` lamp glass readback case. Check overlapping BLEND surfaces and sorting during camera movement. |
| P2 | [CPU particles and billboard rendering](034-cpu-particles.md) | Start with chimney smoke using the existing forward translucency path and measure the CPU baseline. |
| P2 | Weighted Blended OIT for smoke and particles | After the particle baseline, compare Weighted Blended OIT with current alpha blending using the same overlapping emitters, particle seed, camera path and resolution. Check sorting pops and color or opacity differences in motion. Measure median and p95 GPU time at several particle counts, including accumulation, compositing and any baseline GPU sorting. |
| P2 | [SSAO stability and filtering](019-ssao-stability-and-filtering.md) | Compare raster and compute SSAO with XeGTAO on the same camera path. Check motion, contact regions, filtering quality and GPU cost. |
| P2 | [D3D12 Work Lists for G-buffer and shadows](042-d3d12-work-lists.md) | Capture an `ExecuteIndirect` baseline. Prototype Tier 1 G-buffer on a compatible SDK and driver before extending to shadows. |
| P2 | Engine scaling | Measure texture cache, compression, mip generation, shader reload and job scheduling as assets grow. Evaluate descriptor and upload reuse, asset IDs and scene reload lifetime with concrete workloads. Consider configurable input, fixed timesteps or shared pass abstractions when a feature or measurement calls for them. |

### Natural environments and weather

These candidates extend the terrain, atmosphere and particle systems. P1
for M7 identifies the near-term improvements to the existing terrain and
foliage paths. P2 covers later effects and conditional research. Start with
small outdoor reference scenes within the existing 64 × 64 m and 128 × 128 m
terrain sizes. Use [064](064-editor-render-comparison.md)'s comparison
procedure with fixed cameras, repeatable motion and matched exposure at
1920 × 1080. Record median and p95 full-frame and affected GPU pass times,
CPU simulation cost where applicable, and peak VRAM. Compare against the
16.67 ms frame target for RTX 3060, recording the actual test adapter.

Author environment parameters through [088](088-environment-editor.md) and
[089](089-weather-editor.md), and vegetation through [090](090-foliage-editor.md),
[091](091-vegetation-asset-editor.md) and [092](092-biome-editor.md). These tools
connect to the runtime systems as they become available.

| Priority | Idea | Scope and first comparison |
|---|---|---|
| P1 for M7 | [Shared wind for natural environments (084)](084-shared-wind.md) | Establish a scene-wide velocity field with gusts, turbulence, altitude and local zones. Begin with cheap analytic sampling and shared deformation for existing instanced grass and trees, including previous-frame positions, normals, shadows and conservative bounds. Add editor controls, then particle advection and cloud motion when their baselines are available. Compare a GPU XZ velocity grid only after measuring repeated sampling and local-zone cost; use the NVIDIA Forest wind solver as a reference. |
| P1 for M7 | Procedural grass rendering with mesh shaders | Build on the [implemented foliage brush and instancing](039-level-population-tools.md#2-foliage), the shared wind model and the density and layer plan in [069](069-editor-terrain-layers.md). Use [AMD's procedural grass reference (2024)](https://gpuopen.com/learn/mesh_shaders/mesh_shaders-procedural_grass_rendering/) to generate curved blades from deterministic patch parameters and reduce blade detail with distance. Check mesh shader tier and add the render device path on a supported test adapter. Keep the indexed-instancing baseline. Use the existing terrain cover and height samples, preserve placement and coverage after terrain edits, and extend the same deformation to depth, shadows and motion vectors. Compare matched density, wind and camera paths, including GPU time for all geometry passes, overdraw, LOD transitions and VRAM. |
| P1 for M7 | Thin foliage transmission / two-sided foliage shading | Start with one backlit leaf in the existing deferred PBR and alpha-masked mesh paths. Use [physically based leaf translucency](https://www.cg.tuwien.ac.at/research/publications/2007/Habel_2007_RTT/) as a reference. Define a foliage material flag, transmission color and strength or thickness. Keep opaque depth coverage and alpha-mask shadow behavior consistent. Use the [material inspector](059-editor-materials.md) when available to author the parameters. Compare front and rear lighting against ordinary double-sided PBR on one leaf and [039](039-level-population-tools.md#2-foliage)'s grass patch. Check attenuation in shadow, energy balance, G-buffer bandwidth and lighting cost. |
| P1 for M7 | Practical Real-Time Hex-Tiling | Extend the existing [triplanar terrain G-buffer shader](../../engine/shaders/gbuffer_terrain.hlsl) with [Mikkelsen's 2022 hex-tiling method](https://jcgt.org/published/0011/03/05/). Begin with a single soil or sand layer, then evaluate mixed cover layers. Apply consistent rotations, offsets and gradients to albedo and packed material maps and transform normal gradients into a common basis before blending. Compare repetition, texture contrast, mip stability, terrain chunk seams and texture sampling cost against the current shader. Test the worst-case combination of projections and material layers before broad adoption. |
| P1 for M7 | Dynamic wetness and precipitation response | Build on terrain PBR, SSR and [terrain layer authoring](069-editor-terrain-layers.md). Start with a controllable wetness parameter and local wetness or exposure mask, then add accumulation, drying, puddle masks and rain ripples. Compare material darkening, roughness, reflection behavior and dry/wet boundaries with [Wicked Engine's 2024 approach](https://wickedengine.net/category/devblog/2024/12/10/wicked-engines-graphics-in-2024/index.html). Integrate precipitation and shelter coverage after [034](034-cpu-particles.md) and the weather controls exist. Compare dry, wet, sheltered and drying surfaces with fixed lighting and moving reflections. |
| P2 | GPU hydraulic terrain erosion | Use [033](033-heightmap-terrain.md)'s heightfield snapshot, shared chunk borders and existing terrain edit and persistence paths. Compare a compute-based water and sediment transport prototype with [Analytical Erosion (Eurographics 2024)](https://diglib.eg.org/items/0a412929-2e29-4bcb-a597-1a4b2cc558e2) as a procedural alternative. Begin with an editor preview and an undoable application to the heightfield. Check channels, sediment deposition, stable boundaries, recalculated normals, foliage grounding and save/reload. Measure simulation steps and terrain mesh updates separately. Consider interactive erosion during Play after measuring the editor tool. |
| P2 | Real-time glints for sand, snow and ice | Compare [Deliot and Belcour (2023)](https://arxiv.org/abs/2306.05051) with [Evaluating and Sampling Glinty NDFs in Constant Time (2025)](https://doi.org/10.1145/3763282). Start with an opt-in material in DeferredRenderer and a directional light, then evaluate environment lighting and integration with supported reflections. Compare to the existing GGX BRDF with a close-up material and a distant terrain view. Check projected footprint filtering, highlight intensity, TAA flicker, sampling cost and the G-buffer material contract. Extend sand and snow materials after the baseline. |
| P2 | Realistic water and rivers | Extend the [pond prototype](039-level-population-tools.md#4-water) to a spline-authored river with adjustable width, depth and flow speed. Start with a bounded water surface, animated waves, Fresnel reflection, refraction of opaque scene color, depth-dependent absorption and shoreline blending. Add directional flow, bank foam, ripples around obstacles and cascades where useful. Evaluate the existing [reflection paths](047-hybrid-reflections.md) for water-surface compatibility and retain a sky reflection fallback. Test clear and deep water, shallow banks, camera motion, downstream flow and terrain seams. |
| P2 | Water caustics | After the pond has stable waves, depth-dependent absorption and refraction, project an approximate animated caustic pattern onto submerged receivers in linear HDR. Compare a compute-based baseline with [NVIDIA's ray-traced caustics approach](https://developer.nvidia.com/blog/generating-ray-traced-caustic-effects-in-unreal-engine-4-part-2) after the [DXR visibility prototype](040-cornell-gi-comparison.md#restir-gi-plan). Check light direction, receiver depth and occlusion, shoreline transitions, temporal artifacts and incremental cost. Separate caustic illumination from the water surface reflection and account for shared direct-light energy. |
| P2 | Dynamic sky and day/night cycle | Extend the HDR environment and sun disk with an analytic sky or atmospheric scattering LUTs. Animate solar elevation, sky color, daylight intensity, sunrise, sunset and twilight. Keep the visible sun, directional shadows, diffuse sky lighting and specular reflections consistent as conditions change. Reuse the aerial perspective and volumetric cloud candidates for haze, moving clouds and cloud shadows. Compare fixed morning, noon and sunset views and a continuous time-of-day transition, including environment update cost and exposure adaptation. |
| P2 | Volumetric clouds and cloud shadows (Nubis³) | Build on dynamic sky, [shared wind (084)](084-shared-wind.md) and [volumetric lighting](030-volumetric-light-shafts.md)'s transmittance and HDR composition contract. Start with a weather-map-driven cloud layer, altitude-dependent advection, directional scattering, temporal reconstruction and a cloud transmittance map for terrain shadows. Evaluate [Nubis³ (Guerrilla, SIGGRAPH 2023)](https://advances.realtimerendering.com/s2023/index.html) for detailed voxel clouds visible at close range once the layer is measured. Check cloud silhouettes, shadow alignment, storm motion, history rejection, memory and ray-march cost. |
| P2 | Night sky and northern lights (aurora borealis) | Build on the dynamic sky with stars, a moon, moonlight and a controllable HDR aurora. Evaluate animated emissive curtains using ray marching or layered geometry, with spatial variation in color, intensity and altitude. Check occlusion by terrain and clouds, temporal stability, exposure and the appearance in reflections. Evaluate the cost of including aurora radiance in environment lighting separately. |
| P2 | Dynamic snow accumulation and footprints | Build on [033](033-heightmap-terrain.md)'s terrain deformation and [069](069-editor-terrain-layers.md)'s layer masks. Start with a snow coverage mask controlled by precipitation, exposure and slope. Add shallow footprints and tracks, gradual accumulation and melting, and wetness integration. Use bounded height or displacement updates and preserve terrain contact, grass visibility and save/reload. Extend to snow particles after [034](034-cpu-particles.md) and shared wind. Compare an undisturbed snowfield with repeated footprints, snowfall and melting. Check sensitivity to lighting, shadows and surface movement. |
| P2 | Sparse volumetric fluid simulation (NVIDIA Flow research) | After [034](034-cpu-particles.md) and [030](030-volumetric-light-shafts.md), compare local smoke or steam from a simple density volume with sparse GPU fluid simulation. Review [NVIDIA Flow](https://github.com/NVIDIAGameWorks/Flow) for domain allocation, advection and interaction with wind and obstacles. Verify the currently available version, license, D3D12 compatibility, build and target-adapter support before choosing between integration and an engine-owned prototype. Test one smoke or steam source, measure simulation and ray marching separately, and include memory, compositing and density behavior during motion. |
| P2 | Desert dunes and wind-driven sand | Use procedural or authored heightfields with sand ripples and slope-dependent material detail for a small desert scene. Build on shared wind and the [particle baseline](034-cpu-particles.md) for near-ground saltation, drifting sand and dust plumes. Add soft-particle depth fading and evaluate volumetric dust or GPU simulation if the measured baseline warrants it. Check silhouette and material detail at grazing angles, particle occlusion and overdraw, wind direction changes and stable motion. Consider moving dune surfaces and erosion after the visual baseline. |
| P2 | Aeolian erosion and evolving dunes (Desertscape Simulation) | Extend the desert scene and shared wind with GPU sand transport, deposition and terrain evolution based on [Real-Time Desertscapes Simulation with CUDA (2024)](https://www.scitepress.org/publishedPapers/2024/123156/pdf/index.html). Reuse heightfield buffers, editor snapshots and the lessons from hydraulic erosion. Start with a bounded terrain and two wind directions. Check sand mass balance where applicable, shelter behind obstacles, dune shape, chunk seams and simulation cost. Compare a controllable editor simulation before enabling continuous runtime evolution. |
| P2 | [Scalable animated vegetation and forest rendering (085)](085-scalable-vegetation.md) | After the shared wind and foliage baseline, compare per-vertex bending with hierarchical trunk, branch and crown animation, independent animation LOD, geometry reuse and spatially grouped GPU-driven instancing. Use [NVIDIA Forest](https://github.com/nvpro-samples/dx12_forest_ray_tracing) and [Nanite Foliage](https://dev.epicgames.com/documentation/en-us/unreal-engine/nanite-foliage) as references. Evaluate ordinary LODs/impostors before a distant voxel proxy; measure all geometry passes and memory at matched coverage. |
| P2 · Research | Real-Time GPU Tree Generation with Work Graphs | Evaluate [AMD and Coburg University's 2025 tree generation method](https://gpuopen.com/download/Real-Time_GPU_Tree_Generation.pdf) after procedural grass and [085's](085-scalable-vegetation.md) imported-tree baseline. Check SDK, driver and adapter support for Work Graphs with Mesh Nodes and determine the render device additions independently of Work Lists. Start with one parametric trunk and branches, then add leaves, LOD, wind and seasonal variants. Compare matched imported trees with the generated variants, including generation, G-buffer, shadows, motion vectors and VRAM. A compute or conventional mesh path remains available on unsupported devices. |
| P2 · Research | Procedural vegetation authoring | After the first [Vegetation Asset Editor (091)](091-vegetation-asset-editor.md) workflow and [085](085-scalable-vegetation.md)'s tree representation, evaluate [Epic's Procedural Vegetation Editor](https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-vegetation-editor-in-unreal-engine) for seed-based growth parameters, branch and leaf placement, reusable mesh output and wind-response metadata. Start with one editable species, preview, bake, undo and reload. Consider a node-based interface after the parameterized workflow is validated. |
| P2 · Foundation for natural-scene RT | Terrain and foliage visibility in ray tracing | The [current renderer](../../engine/source/render/source/deferredrenderer.cpp) appends terrain and instanced foliage beyond the cached opaque mesh range used by Software GI scene preparation and the sky tracing path. Extend the existing ray-scene contract to test one terrain chunk and a small foliage patch, including alpha-mask visibility, material lookup, resource lifetime and updates after terrain edits or wind deformation. Verify the rays against the raster scene and a small reference before comparing GI and reflections. Measure BVH memory, build/refit cost and traversal separately from lighting and denoising. Begin with static geometry and extend to motion on supported tracing backends. |
| P2 · Research | Ray tracing animated foliage with tetrahedral cages | After the natural-scene RT visibility baseline and [DXR prototype](040-cornell-gi-comparison.md#restir-gi-plan), investigate [AMD's tetrahedral-cage method (HPG 2026)](https://gpuopen.com/learn/ray-tracing-massive-amounts-animated-geometry/). Check the required intersection and acceleration-structure capabilities on the selected backend. Prototype a single deforming plant with a low-resolution cage and reusable rest-pose geometry, then compare multiple independently moving instances against ordinary per-instance BLAS refit/rebuild. Check ray hits, mask coverage, deformation error, BVH update and traversal cost and VRAM. Expand only if the baseline demonstrates a meaningful bottleneck and the approximation is acceptable. |
| P2 · Research | NVIDIA RTX Mega Geometry for animated forests | After [085](085-scalable-vegetation.md), the natural-scene RT visibility baseline and DXR, investigate the [DX12 Forest sample](https://github.com/nvpro-samples/dx12_forest_ray_tracing) and [cluster/PTLAS API](https://github.com/NVIDIA-RTX/Whitepapers/blob/main/dx_clusters_and_ptlas/README.md). Query CLAS, PTLAS and opacity micromap support independently; compare regular BLAS/TLAS with the supported options on a small wind-animated forest. Record traversal, updates, geometry/AS memory and ray/raster agreement. Scale density only after verifying the test adapter and conventional baseline. |

Suggested sequence within the environment track:

1. Begin Hex-Tiling, thin foliage transmission and the first [wind slice](084-shared-wind.md)
   alongside the current terrain tools. Establish the grass instancing
   comparison before adding mesh shaders. Start the wetness material
   independently, then connect it to precipitation.
2. Develop dynamic sky and the first pond independently. Add clouds and
   aurora after the sky, and caustics after the water surface. Build the
   particle baseline for sand, rain and snow. Extend the same wind model.
3. Add terrain erosion, changing snow cover, material glints and evolving
   dunes as independent prototypes. Evaluate sparse fluids after the
   volume and particle baselines.
4. Compare hierarchical animation and geometry LOD in [085](085-scalable-vegetation.md),
   then investigate GPU tree generation, distant voxel proxies and procedural
   authoring as separate experiments. Extend terrain and foliage visibility
   in the existing tracing path before tetrahedral-cage and RTX Mega Geometry
   comparisons.
