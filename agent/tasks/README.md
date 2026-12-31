# Tasks

See the [prioritized backlog](Backlog.md) for candidate work by stage, the
[roadmap](../Roadmap.md) for milestones and the [editor roadmap](../EditorRoadmap.md)
for E1–E10 dependencies and starting points. Track cross-panel work in the
[Editor UX and reliability checklist](../EditorRoadmap.md#editor-ux-and-reliability).

This index reflects `1204218` and the working tree. The editor roadmap and
tasks 052–076 are **uncommitted plans**. Task 040 also contains uncommitted
experiment notes. Verification results in individual reports apply to the
revisions tested there. For current commands and controls, see the
[documentation index](../../docs/README.md).

| Task | Status |
|---|---|
| [001 — baseline rendering](001-render-baseline.md) | Original proposal. Tasks 002–005 cover the build, texture, shutdown and resize work and record the checks performed. |
| [002 — restore builds](002-build-fixes.md) | Complete; Debug/Release builds verified, runtime unverified |
| [003 — base-color textures](003-base-color-textures.md) | User confirmed correct display; shutdown warning tracked in 004 |
| [004 — renderer resource lifetime](004-render-resource-lifetime.md) | Complete. User verified sample shutdown on 2026-11-21. |
| [005 — window resize](005-window-resize.md) | Builds and resize smoke check passed. Visual and D3D12 Output checks pending. |
| [006 — engine logging](006-engine-logging.md) | Implemented. Release resize diagnostics verified. |
| [007 — depth prepass](007-depth-prepass.md) | Implemented for opaque meshes. Resize, GPU readback and D3D12 validation passed. |
| [008 — command-line arguments](008-command-line-arguments.md) | Implemented. Parser and sample startup verified. |
| [009 — RenderDoc capture](009-renderdoc-launch.md) | In-process capture and pass order verified. |
| [010 — refactor capture-tool startup](010-capture-tool-refactor.md) | Partially implemented. [PIX and RenderDoc](../../docs/gpu-capture-tools.md) share capture logic. The parser still copies its state. |
| [011 — opaque G-buffer pass](011-gbuffer-pass.md) | Implemented. Capture and GPU readback verified. |
| [012 — deferred directional lighting](012-deferred-directional-lighting.md) | Implemented. Directional and point light readbacks passed. The light count and controls are historical. The task's performance baseline remains open. |
| [013 — Dear ImGui integration](013-imgui-integration.md) | Implemented. Render device overlay, resize and input routing verified. |
| [014 — Refactor the ImGui integration](014-imgui-refactor.md) | Planned. |
| [016 — Postprocess and debug render views](016-postprocess-and-debug-views.md) | Implemented. |
| [017 — Standardize CRLF line endings](017-crlf-line-endings.md) | Planned. |
| [018 — Standardize C++ and HLSL indentation](018-code-indentation.md) | Planned. |
| [019 — SSAO stability and filtering](019-ssao-stability-and-filtering.md) | Open. Includes raster and compute SSAO, XeGTAO tuning and RELAX tests. Broader comparisons during motion remain open. |
| [020 — Assertion diagnostics](020-assertion-diagnostics.md) | Implemented. Debug diagnostics include D3D12 descriptor allocator state. |
| [021 — Source line length](021-line-length.md) | Open. Bring existing first-party C++ and HLSL within 150 characters per line. |
| [022 — Forward translucency](022-forward-translucency.md) | Implemented. Verified blending order, opaque occlusion and the village lamp glass. |
| [030 — Volumetric light shafts](030-volumetric-light-shafts.md) | Planned. The fog scaffold was removed. |
| [031 — HDR lens flare](031-lens-flare.md) | Planned. The bloom and flare scaffolds were removed. |
| [032 — Auto exposure and eye adaptation](032-auto-exposure.md) | In progress. Histogram metering and adaptation are available, off by default. Scene switching, bright sources and GPU cost remain open. |
| [033 — Small heightmap terrain](033-heightmap-terrain.md) | Terrain creation, sculpting and coverage implemented. Layer authoring continues in 069. |
| [034 — CPU particles and billboard rendering](034-cpu-particles.md) | Planned. The forward translucency prerequisite is in place. |
| [035 — RmlUi game HUD prototype](035-rmlui-hud.md) | In progress. Showcase uses RmlUi for the [F6 menu and transition overlay](../../docs/level-transitions.md). |
| [036 — Reduce build times](036-build-time-optimization.md) | Planned. |
| [037 — Visual Studio Deploy configuration](037-deploy-build.md) | Implemented. Local build and package smoke tests passed. Testing on a separate machine without Visual Studio remains open. |
| [038 — RmlUi Designer](038-rmlui-designer.md) | Planned. P2 · E10. Preview and edit project RML and RCSS. |
| [039 — Level population tools](039-level-population-tools.md) | Terrain placement and grass brush implemented. Roads remain planned. See 067 and 069 for extensions. |
| [040 — Cornell Box indirect lighting comparison](040-cornell-gi-comparison.md) | In progress. Includes RSM, SSGI and software GI comparisons. The latest shared BVH changes and measurements are uncommitted. |
| [041 — Batch depth-only shadow draws](041-shadow-draw-batching.md) | Complete. CSM atlas and cubemap depth comparisons passed. |
| [042 — D3D12 Work Lists](042-d3d12-work-lists.md) | Planned. G-buffer prototype before CSM and point shadows, conditional on SDK and driver support. |
| [043 — Shader profile export](043-shader-profile-export.md) | Planned. Export DXC artifacts first, then attach GPU-specific metrics. |
| [044 — FidelityFX SPD for reflection depth hierarchy](044-spd-hiz-sssr.md) | Planned. Compare reference and SPD pyramids with the same traversal. |
| [045 — FidelityFX Brixelizer GI](045-brixelizer-gi.md) | Deferred experiment outside the v0.1.0 release path. |
| [046 — Hi-Z occlusion culling](046-hiz-occlusion-culling.md) | Current-frame prototype enabled by default. Measured in Sponza and Village. Larger occlusion-heavy workloads remain open. |
| [047 — Hybrid reflections with Radeon Rays](047-hybrid-reflections.md) | Linear SSR and hierarchical SSSR fallback implemented and benchmarked on Sponza. Further motion and reflection quality validation remains open. |
| [048 — Experimental Capsaicin renderer](048-capsaicin-renderer.md) | Planned. Standalone GI-1.2 comparison, then optional IRenderer implementation. |
| [049 — SHaRC radiance cache](049-sharc-radiance-cache.md) | Planned after ReSTIR GI in DeferredRenderer. |
| [050 — ReSTIR PT Enhanced](050-restir-pt-enhanced.md) | Planned after ReSTIR GI. |
| [051 — Neural Radiance Cache comparison](051-neural-radiance-cache.md) | Post-release. Use SHaRC as a comparison baseline. |
| [052 — LedGiShow benchmark scene](052-led-gi-showcase-scene.md) | Planned for BorealShowcase dynamic GI comparisons. |
| [053 — Undo history for scene edits](053-editor-edit-history.md) | Planned. P0 · E1. Cover properties, folders and compound gestures. |
| [054 — Save As and recovery](054-editor-save-recovery.md) | Planned. P0 · E1. Recover interrupted edits and keep valid backups. |
| [055 — Object identity and duplication](055-editor-object-identity.md) | Planned. P0 · E2. Keep stable references through rename, duplication and reload. |
| [056 — Multi-selection and group editing](056-editor-multi-selection.md) | Planned. P0 · E2. Edit sets, parent objects and paste across levels. |
| [057 — Asset import and validation](057-editor-asset-validation.md) | Planned. P0 · E3. Repair references before load and validate Deploy inputs. |
| [058 — Content Browser and reimport](058-editor-content-browser.md) | Planned. P0 · E3. Browse project assets and resolve reimport conflicts. |
| [059 — Material inspector and instances](059-editor-materials.md) | Planned. P0 · E4. Edit one mesh slot without changing shared source data. |
| [060 — Model and texture viewers](060-editor-asset-viewers.md) | Planned. P2 · E4. Inspect models, channels, mips, formats and compression. |
| [061 — Editor render settings and profiling](061-editor-render-settings.md) | Planned. P1 · E5. Share pass controls, performance data and capture tools with Showcase. |
| [062 — Output Log and shader diagnostics](062-editor-diagnostics.md) | Planned. P1 · E5. Expose errors and the active shader reload state. |
| [063 — Camera bookmarks and fixed resolution](063-editor-camera-bookmarks.md) | Planned. P1 · E6. Return to a saved view independently of panel size. |
| [064 — Render comparison and benchmarks](064-editor-render-comparison.md) | Planned. P1 · E6. Compare A/B captures and export repeatable Release measurements. |
| [065 — Pixel Inspector](065-editor-pixel-inspector.md) | Planned. P1 · E6. Inspect a selected pixel and its material and lighting inputs. |
| [066 — Geometry and rendering diagnostics](066-editor-debug-views.md) | Planned. P1 · E6. Extend existing views with overlays and cost heatmaps. |
| [067 — Blockout and surface placement](067-editor-blockout.md) | Planned. P1 · E7. Build test rooms and place objects on meshes. |
| [068 — Lighting and environment tools](068-editor-lighting.md) | Planned. P1 · E7–E8. Edit lights in the viewport and preserve environment presets. |
| [069 — Terrain and foliage layers](069-editor-terrain-layers.md) | Planned. P1 · E8. Start with the cover picker and verify brush edits across seams. |
| [070 — Sequencer and camera paths](070-editor-sequencer.md) | Planned. P2 · E9. Start with repeatable motion and light changes for LedGiShow. |
| [071 — Play controls and project launch](071-editor-play-controls.md) | Planned. P2 · E10. Step a simulation and launch the selected project level. |
| [072 — Workspace and preferences](072-editor-workspace.md) | Planned. P2 · E10. Save layouts, shortcuts, navigation and orthographic views. |
| [073 — Prefabs](073-editor-prefabs.md) | Planned. P2 · E10. Reuse object hierarchies with instance overrides. |
| [074 — Material graph](074-editor-material-graph.md) | Planned. P2 · E10. Preview and validate a small PBR graph. |
| [075 — Scene statistics and asset audit](075-editor-asset-audit.md) | Planned. P2 · E10. Trace resource usage and flag expensive or unreachable assets. |
| [076 — Project settings and console](076-editor-project-settings.md) | Planned. P2 · E10. Manage saved project defaults and temporary commands. |
| [077 — Shader source layout and path resolution](077-shader-source-paths.md) | Planned. P1. Explicit shader roots, includes and portable dependency identity. |
| [078 — Shader registration and permutations](078-shader-permutations.md) | Planned. P1. Per-stage requests and typed permutation dimensions. |
| [079 — Persistent shader bytecode and artifact cache](079-shader-bytecode-cache.md) | Planned. P1. Share validated DXIL artifacts in memory and across launches. |
| [080 — Pipeline state keys and D3D12 PSO caching evaluation](080-pso-cache.md) | Planned. P1. Compare driver caching and precaching with explicit native disk storage. |
| [081 — Background compilation, Hot Reload and PSO precaching](081-shader-compilation-scheduling.md) | Planned. P2. Measure latency, then evaluate worker compilation and warm-up. |
| [082 — Offline shader compilation and Deploy packages](082-offline-shader-cooking.md) | Planned. P1 for M6. Cook required variants and package DXIL using the shared compiler. |
| [083 — Boreal Engine v0.1.0](083-engine-release.md) | P0. [Windows preview](083-windows-validation.md) tested. Verify final revision, target hardware, distribution terms and release fixtures. |
| [084 — Shared wind for natural environments](084-shared-wind.md) | Planned. P1 for M7. Animate existing foliage through one wind field, then connect particles and clouds. |
| [085 — Scalable animated vegetation and forest rendering](085-scalable-vegetation.md) | Planned research. P2. Compare hierarchical animation and LOD, then evaluate procedural generation and forest RT techniques. |
| [086 — PSO Recorder and loading-time replay](086-pso-recorder.md) | Planned. P1. Record portable pipeline descriptions and prewarm a reproducible working set for 080. |
| [087 — Shader permutation stripping](087-shader-permutation-stripping.md) | Planned. P1 for M6. Reduce cooked variant count while retaining all supported runtime paths. |
| [088 — Environment Editor and Environment Assets](088-environment-editor.md) | Planned. P1 · E8/M7. Reusable profiles, live environment tabs and daily timeline. |
| [089 — Weather Presets and Weather Map Editor](089-weather-editor.md) | Planned. P2 · E8/M7. Preview preset transitions and paint regional weather maps. |
| [090 — Foliage Editor](090-foliage-editor.md) | Planned. P1 · E8/M7. Extend current brush with multi-species placement, filters, region fill and manual overrides. |
| [091 — Vegetation Asset Editor](091-vegetation-asset-editor.md) | Planned. P1 · E8/M7 for species assets; P2 for procedural generation. Reusable plant settings and preview. |
| [092 — Biome Editor and seeded distribution](092-biome-editor.md) | Planned. P2 · E8/M7. Generate mixed-species regions while preserving manual edits. |
| [093 — Deferred decals and ray hit materials](093-deferred-decals.md) | In progress. Intel Sponza base color implemented for raster and all software ray surface hits. GPU and reference comparisons pending. |
| [094 — Sustain 30 FPS](094-30-fps.md) | P0. [Nine uncapped routes](../research/software-tracing-budget/release-pacing.md) passed on the laptop. Capped runs averaged 30.00 FPS. Check delivery outliers and repeat on the target hardware. |
| [095 — Graphics presets](095-graphics-presets.md) | Selectable [Quarter, Half and Full](../research/software-tracing-budget/presets.md) with two GI hits. Validate presentation on the release build and target hardware. |
| [096 — DXR backend](096-dxr-backend.md) | P0. GPU motion, lighting, Tier 0 fallback, live presets, Editor and packaged startup passed on the test laptop. Repeat for the final revision. |

Document substantial tasks that benefit from continuity across chats, not every
minor edit. File name: `NNN-short-topic.md`. Keep the table current.

## Template

```markdown
# NNN — Task title

Date:
Status: proposed / planned / in progress / blocked / complete / cancelled
Related roadmap milestone:
Authorization: user request

## Outcome and scope
Observable result; included and excluded work.

## Acceptance criteria
- Verifiable completion conditions.

## Plan
- Small steps and dependencies.

## Completed work
Actual changes only; links to code and decisions.

## Verification
Version/commit and uncommitted changes, environment, configuration, commands,
expected/actual results and existing logs/screenshots.
Use passed / failed / blocked / not-run. Use visual-unverified when the image
was not observed. Never invent evidence paths.

## Limitations and continuation
Remaining work, any blocking reason and a concrete next step.
```

A task document does not authorize implementation. Completion requires acceptance
criteria to be met or scope explicitly revised; unavailable verification is not success.
