# Current state — December 1, 2026

Baseline: `353e0e3` (`perf(render): batch level texture uploads behind a graphics fence`). This snapshot summarizes committed source, not untracked experiments.

## Implemented

- DirectX 12 deferred PBR renderer with forward translucency, material import, FXAA/TAA, cascaded directional PCF/PCSS shadows, raster/compute SSAO and histogram exposure metering.
- Dear ImGui editor: project browser, C++ starter project generation, level persistence, viewport picking, transform gizmos, undo/redo, and viewport/fullscreen Play.
- Preserved imported model hierarchy.
- Separate BorealShowcase solution; Debug, Release and Deploy configurations.
- Single-level and multi-level packaging through the editor.
- Runtime level-change requests and status reporting, worker scene import and texture preparation, and graphics-fence-gated activation after batched texture uploads.

## Changes since the rendering overview

| Work | Source commits |
|---|---|
| Deploy configuration | `eecf23f` |
| Separate Showcase solution | `706552c` |
| Initial editor and hierarchy | `6e93326`, `2ba8cd3` |
| Level authoring and project browser | `155cbd9`, `db25171` |
| Picking, undo and fullscreen Play | `6b0d15d` |
| Level/project packaging | `1324c1b`, `691cd66` |
| Runtime transitions and status | `af56728`, `7ef59a9` |
| Worker preparation and upload batching | `748aef7`, `353e0e3` |

## Verification and limits

This documentation update inspected the source and Git history. A subsequent media pass launched the existing Release editor, opened BorealShowcase and captured the material-test scene with Outliner, transform properties and gizmo visible. This verifies that displayed workflow only; the exact source revision of the binary is not established. No rebuild, package test on another machine, or frame/loading-time measurement was performed. The other gallery images are earlier rendering captures.

Known scope limits:

- Static asset workflows; broad format/material compatibility remains asset dependent.
- Selected-level packaging stages GLB, glTF and OBJ resources; editor FBX import is a separate capability.
- No claim of hitch-free level changes, streaming-world support, performance gains, or meeting the target hardware frame budget.
- Auto exposure applies the target immediately; gradual eye adaptation is pending.
- Windows/DirectX 12 is the implemented platform/backend.

## Guides

- [Build and launch](../README.md#build)
- [Editor](editor.md)
- [Level transitions](level-transitions.md)
- [GPU debugging](gpu-capture-tools.md)
