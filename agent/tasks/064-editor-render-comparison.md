# 064 — Render comparison and repeatable benchmarks

Status: planned. Priority: P1. Stage: E6.

## Starting point

Use [render presets](061-editor-render-settings.md), [fixed camera views](063-editor-camera-bookmarks.md)
and the [Cornell Box procedure](040-cornell-gi-comparison.md). Switching debug
views invalidates motion history in [DeferredRenderer](../../engine/source/render/source/deferredrenderer.cpp).
The comparison must control history and warm-up for each capture.

## Steps

1. Run A and B sequentially from the same scene state, camera, resolution,
   exposure, time step and seed. Record the settings diff and effective methods.
   Reset temporal histories and relevant caches before each run. Use matching
   warm-up and sample counts. Restore the original state on completion or cancel.
2. Save linear HDR and SDR previews without editor overlays. Compare side by
   side, with a split slider, by flicker and by absolute difference in linear
   space. Check alignment, resolution and color space for path-traced references.
3. Time separate Release runs without UI, frame capture or export overhead.
   Export JSON metadata and CSV samples with revision, adapter, driver, VSync,
   resolution, preset, warm-up, frame count, timings and peak VRAM. Separate
   setup cost from steady-state frame and GPU pass times.

## Acceptance criteria

- Repeat A against itself at 1920 × 1080 and report variation. Compare GI off
  and on at 0 EV in Cornell Box using Final and Indirect Only. Warm up again
  after changing views. Flag mismatched inputs and unsupported modes.
- Recompute median and p95 frame and GI GPU times from the export. Compare
  frame time with the 16.67 ms target on the recorded hardware.
- Once [sequencer playback](070-editor-sequencer.md) is available, replay the
  same camera, light and occluder tracks in [LedGiShow](052-led-gi-showcase-scene.md)
  and inspect matching frames for ghosting and delayed lighting.
