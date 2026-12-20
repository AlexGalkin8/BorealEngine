# 061 — Render settings and pass diagnostics in the editor

Status: planned. Priority: P1. Stage: E5.

## Starting point

[Engine](../../engine/source/engine/source/engine.cpp) creates the standalone
[Debug Menu](../../engine/source/engine/source/debugmenu.cpp) only without a
viewport host. The editor already exposes render target views. Reuse the
runtime pass controls and diagnostics in the editor workspace.

## Steps

1. Share the settings model and pass controls between hosts. Start with GI,
   SSR, hybrid reflections and denoising. Show the requested method, actual
   method and any reason for fallback. Extend to AO, shadows, AA and postprocessing.
2. Keep viewport state local. Save named render presets separately from the
   level. Route explicit level changes to exposure, diffuse IBL intensity and
   point shadow budget through [edit history](053-editor-edit-history.md).
3. Expose Pass Map, resource previews, CPU/GPU pass timings, draw calls, VRAM,
   BVH and ray traversal counters. Enable detailed collection on demand. Offer
   frame capture when a [RenderDoc or PIX backend](../../docs/gpu-capture-tools.md) is active.
4. Keep viewport controls available for debugging during Play without drawing
   selection, grid or placement helpers. Preserve the original level on Stop.

## Acceptance criteria

- Open Intel Sponza in both hosts. Match camera and resolution, switch GI and
  reflection modes, and confirm the same active passes and fallback status.
- Apply a preset, enter and exit Play, then restore defaults. Preview changes
  leave the level clean. Explicit level edits support undo, save and reload.
- Verify a supported frame capture and the unavailable state without a backend.
  Check profiling-disabled builds, panel closure and restoration of Final.
