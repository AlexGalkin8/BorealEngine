# 070 — Sequencer Lite and repeatable scene playback

Status: planned. Priority: P2. Stage: E9.

## Starting point

The [scene loader](../../engine/source/scene/source/sceneloader.cpp) supports
oscillating model translation. [LedGiShow](052-led-gi-showcase-scene.md) needs
repeatable camera, emission and occluder changes. Start with Sequencer Lite
when the first dynamic comparison needs it. Static comparisons can proceed independently.

## Steps

1. Build a camera path from [bookmarks](063-editor-camera-bookmarks.md) or
   record viewport motion. Save timed poses, vertical FOV and a fixed sample
   interval. Define interpolation, frame zero and end behaviour.
2. Bind one moving occluder, light colour and intensity, and a panel's
   [emissive override](059-editor-materials.md) to [stable scene references](055-editor-object-identity.md).
   Report unresolved bindings. Preview on a copy and restore the authored state on stop.
3. Let the editor and [comparison runner](064-editor-render-comparison.md)
   evaluate the same sequence by frame index. On seek or restart, reset temporal
   history and replay from a known start for comparable captures. Keep exposure,
   warm-up and sampling fixed across runs. Record the sequence revision and frame.
4. Expand to a timeline for multiple camera, transform, light and material tracks
   after the Lite workflow is verified. Add key editing, scrubbing, looping and undo.

## Acceptance criteria

- Save, reopen and replay twice at different presentation rates. Compare camera
  matrices, light values and actor transforms at matching frames. Check that
  renaming or removing a target cannot redirect the track to another object.
- In LedGiShow, repeat an emission change and an occluder crossing. Compare
  Final and Indirect Only at matched frames. Report emissive GI support for
  each method separately from the visible panel colour.
- Preserve the [scene credit requirements](052-led-gi-showcase-scene.md#acceptance-criteria)
  in shared captures. Credit Yothuba (GitHub Yothuba3) for the original scene
  and identify the BorealEngine adaptation separately.
