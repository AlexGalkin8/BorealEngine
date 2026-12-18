# Tasks

See the [prioritized backlog](Backlog.md) for candidate work by stage and the
[roadmap](../Roadmap.md) for milestone exit criteria.

| Task | Status |
|---|---|
| [001 — baseline rendering](001-render-baseline.md) | Proposed; implementation not started |
| [002 — restore builds](002-build-fixes.md) | Complete; Debug/Release builds verified, runtime unverified |
| [003 — base-color textures](003-base-color-textures.md) | User confirmed correct display; shutdown warning tracked in 004 |
| [004 — renderer resource lifetime](004-render-resource-lifetime.md) | Complete. User verified sample shutdown on 2026-11-21. |
| [005 — window resize](005-window-resize.md) | Builds and resize smoke check passed. Visual and D3D12 Output checks pending. |
| [006 — engine logging](006-engine-logging.md) | Implemented. Release resize diagnostics verified. |
| [007 — depth prepass](007-depth-prepass.md) | Implemented for opaque meshes. Resize, GPU readback and D3D12 validation passed. |
| [008 — command-line arguments](008-command-line-arguments.md) | Implemented. Parser and sample startup verified. |
| [009 — RenderDoc capture](009-renderdoc-launch.md) | In-process capture and pass order verified. |
| [010 — refactor capture-tool startup](010-capture-tool-refactor.md) | Planned. |
| [011 — opaque G-buffer pass](011-gbuffer-pass.md) | Implemented. Capture and GPU readback verified. |
| [012 — deferred directional lighting](012-deferred-directional-lighting.md) | Implemented. Performance baseline pending. |
| [013 — Dear ImGui integration](013-imgui-integration.md) | Implemented. RHI overlay, resize and input routing verified. |
| [014 — Refactor the ImGui integration](014-imgui-refactor.md) | Planned. |
| [016 — Postprocess and debug render views](016-postprocess-and-debug-views.md) | Implemented. |
| [017 — Standardize CRLF line endings](017-crlf-line-endings.md) | Planned. |
| [018 — Standardize C++ and HLSL indentation](018-code-indentation.md) | Planned. |
| [030 — Volumetric light shafts](030-volumetric-light-shafts.md) | Planned. |
| [031 — HDR lens flare](031-lens-flare.md) | Planned; pass scaffold connected. |
| [032 — Auto exposure and eye adaptation](032-auto-exposure.md) | In progress. Temporal adaptation verified in Sponza. |
| [033 — Small heightmap terrain](033-heightmap-terrain.md) | Planned for M7. |
| [039 — Level population tools](039-level-population-tools.md) | Place Objects and the grass brush implemented. Roads and water planned. |
| [034 — CPU particles and billboard rendering](034-cpu-particles.md) | Planned after forward translucency. |
| [035 — RmlUi game HUD prototype](035-rmlui-hud.md) | Planned. |
| [036 — Reduce build times](036-build-time-optimization.md) | Planned. |
| [037 — Visual Studio Deploy configuration](037-deploy-build.md) | Implemented. Local build and package smoke tests passed. |
| [038 — RmlUi Designer](038-rmlui-designer.md) | Planned. |
| [040 — Cornell Box indirect lighting comparison](040-cornell-gi-comparison.md) | In progress. Reference captures and comparison procedure. |
| [041 — Batch depth-only shadow draws](041-shadow-draw-batching.md) | Complete. CSM atlas and cubemap depth comparisons passed. |
| [042 — D3D12 Work Lists](042-d3d12-work-lists.md) | Planned. G-buffer prototype before CSM and point shadows, conditional on SDK and driver support. |
| [043 — Shader profile export](043-shader-profile-export.md) | Planned. Export DXC artifacts first, then attach GPU-specific metrics. |
| [044 — FidelityFX SPD for reflection depth hierarchy](044-spd-hiz-sssr.md) | Planned. Compare reference and SPD pyramids with the same traversal. |
| [045 — FidelityFX Brixelizer GI](045-brixelizer-gi.md) | Planned as the next GI implementation. |
| [046 — Hi-Z occlusion culling](046-hiz-occlusion-culling.md) | Current-frame prototype enabled by default. Measured in Sponza and Village. Larger occlusion-heavy workloads remain open. |
| [047 — Hybrid reflections with Radeon Rays](047-hybrid-reflections.md) | Linear SSR and hierarchical SSSR fallback implemented and benchmarked on Sponza. Further motion and reflection quality validation remains open. |
| [048 — Experimental Capsaicin renderer](048-capsaicin-renderer.md) | Planned. Standalone GI-1.2 comparison, then optional IRenderer implementation. |
| [049 — SHaRC radiance cache](049-sharc-radiance-cache.md) | Planned after ReSTIR GI in DeferredRenderer. |
| [050 — ReSTIR PT Enhanced](050-restir-pt-enhanced.md) | Planned after ReSTIR GI. |
| [051 — Neural Radiance Cache comparison](051-neural-radiance-cache.md) | Planned after SHaRC. |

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
