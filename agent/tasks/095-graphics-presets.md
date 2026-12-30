# 095 — Calibrate Low, Medium and High graphics presets

**Status** — Preset controls prepared. Calibration follows [094, sustained 30 FPS](094-30-fps.md).
[Performance evidence](../research/software-tracing-budget/research.md) · [Editor integration](061-editor-render-settings.md)

## 1. Keep one settings model

Extend the existing [render quality visitor](../../engine/source/engine/source/renderquality.hpp).
It writes and recognizes the same fields for global and per-pass choices. The Simple controls already
expose Low, Medium, High and detected Custom. Keep the current lighting methods and enabled passes,
preserve authored exposure, sun and sky, and leave the scene files unchanged.

High on active software GI uses two hits, Full BRDF and the shared Any Hit + Bounces mode.
The same visitor checks all three when detecting Custom. Single-hit and hybrid choices preserve
inactive continuation controls. Simple displays the effective method and the screen reuse limit.
An explicit override of shared compaction affects both GI and reflections.

The [fullscreen comparison profile](../../docs/command-line.md#fullscreen-software-tracing-check)
runs the Half candidate independently of the global presets. Keep Medium unchanged until the
release checks pass. Record the effective options with each measurement.

## 2. Compare candidate profiles

These are starting points for measurement. Select the Medium row only after 094 passes.

| Setting | Low | Medium | High |
|---|---|---|---|
| Goal | Headroom on slower hardware | Verified 1080p / 30 FPS configuration from 094 | Fidelity reference |
| Software GI | Half, compare cheaper two-hit transport with a single hit | Half, two hits, Full BRDF candidate | Full, two hits, Full BRDF |
| Software specular | Half, preserve the current reflection method | Half with any validated corrections from 094 | Full |
| Linear SSR when enabled | 32 steps | Compare 64 with 128 | 128 |
| Geometry screen error | 4 px | 2 px | 1 px |
| Directional shadow filter limit | Hard | PCF | Scene setting |
| Point shadow filtering | Off | Filtered | Filtered with PCSS |
| XeGTAO quality when active | 0 | 1 | 2 |
| FXAA search steps when active | 4 | 6 | 8 |

- Use the existing NRD profiles as the first control. Preserve the current exact Fresnel, material maps,
  decals and cache behavior. Avoid shifting the average image with a denoiser change to hide a sampling error.
- The one-hit control severely darkened the balcony. Reject it as a quality-preserving substitute.
  If Low still needs it, document the loss and compare an alternative with reduced secondary lighting cost.
- Keep Adaptive 2×2, Adaptive 4×4, Quarter and manual overrides available for independent testing.
  Measure the actual cost order. Adaptive can cost more than fixed Half on the same scene.
- Keep `frame_rate_limit` independent of image quality. Use 0 for throughput measurements and
  30 for delivery checks. A preset cannot guarantee a frame rate on every machine.

## 3. Verify and publish

- Reuse the same configuration in runtime, Debug Menu and later Editor. Support global and per-pass
  application, precise Custom detection, reset and save/reopen. Separate missing fields in old settings
  from an explicit selection. Test switching a preset after manual edits and loading a previous layout.
- Test live Low → High → Medium → Custom changes, scene transitions, resize, history invalidation,
  VRAM peaks and delayed resource release. Preserve inactive method overrides. Confirm the selected
  profile matches the actual resolved settings on the next frame and after restart.
- Run the 094 matrix plus rough and mirror materials. Verify monotonic costs beyond run-to-run spread,
  inspect temporal and spatial quality, and publish per-scene results and exceptions.
  Change the release default only after these checks and explicit selection.
