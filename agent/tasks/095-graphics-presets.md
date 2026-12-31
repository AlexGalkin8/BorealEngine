# 095 — Calibrate Low, Medium and High graphics presets

**Status** — The owner approved the calibrated Low and Medium buttons for Simple on
31 December. High and authored startup quality settings remain unchanged. The separate [094 delivery profile](094-30-fps.md)
passed the uncapped test on the RTX 3070 Ti Laptop. The [live Medium check](../research/software-tracing-budget/release-pacing.md#auto-and-the-medium-button)
recorded 2,039 frames at 30.0017 FPS with Auto on DXR. Repeat with the approved release build
on target hardware before changing startup defaults. [Measurements](../research/software-tracing-budget/presets.md)
[Performance evidence](../research/software-tracing-budget/research.md) · [Editor integration](061-editor-render-settings.md)

## 1. Keep one settings model

Use the [render quality visitor](../../engine/source/engine/source/renderquality.hpp).
It writes and recognizes the same fields for global and per-pass choices. The Simple controls already
expose Low, Medium, High and detected Custom. Keep the current lighting methods and enabled passes,
preserve authored exposure, sun and sky, and leave the scene files unchanged.

All three choices on active software GI use two hits, Full BRDF and the shared Any Hit + Bounces mode.
The same visitor checks all three when detecting Custom. Single-hit and hybrid choices preserve
inactive continuation controls. Simple displays the effective method and the screen reuse limit.
An explicit override of shared compaction affects both GI and reflections.

The [fullscreen comparison profile](../../docs/command-line.md#fullscreen-software-tracing-check)
runs Half with a 1 px mesh error limit and scene-filtered sun shadows. Medium has a different
LOD budget and limits the sun filter to PCF. Keep their timings separate.

## 2. Selectable profiles

Global Low stores the same per-pass sun limit as Medium. Picking Low explicitly in the
Directional Shadows window still selects Hard. Selecting a profile leaves the project's
startup settings, frame cap, exposure, enabled passes and backend unchanged.

| Setting | Low | Medium | High |
|---|---|---|---|
| Goal | Headroom on slower hardware | Target 1080p at 30 FPS pending display checks | Fidelity reference |
| Software GI | Quarter, two hits, Full BRDF | Half, two hits, Full BRDF | Full, two hits, Full BRDF |
| Software specular | Quarter | Half | Full |
| Linear SSR when enabled | 32 steps | 64 steps | 128 |
| Geometry screen error | 4 px | 2 px | 1 px |
| Directional shadow filter limit | PCF | PCF | Scene setting |
| Point shadow filtering | Off | Filtered | Filtered with PCSS |
| XeGTAO quality when active | 0 | 1 | 2 |
| FXAA search steps when active | 4 | 6 | 8 |

- Use the existing NRD profiles as the first control. Preserve the current exact Fresnel, material maps,
  decals and cache behavior. Avoid shifting the average image with a denoiser change to hide a sampling error.
- Keep one hit for active screen reuse. Without it, one hit lost most of the shaded balcony
  light. The two-hit Low is faster on these scenes and preserves the bounce. It loses detail
  on mirror reflections. See the [material tests](../research/software-tracing-budget/presets-ibl-materials.csv).
- Keep Adaptive 2×2, Adaptive 4×4, Quarter and manual overrides available for independent testing.
  Measure the actual cost order. Adaptive can cost more than fixed Half on the same scene.
- Keep `frame_rate_limit` independent of image quality. Use 0 for throughput measurements and
  30 for delivery checks. A preset cannot guarantee a frame rate on every machine.

## 3. Verification

The [CPU checks](../../engine/tests/render/renderqualitycheck.cpp) passed with Release and Deploy
definitions. They cover hybrid and dormant options, restoring the global Low sun limit,
individual Hard, switching from High through Low to Medium, and explicit old controls.
The [scene route](../../engine/tests/render/scenetransitioncheck.cpp) passed on both backends
with the selected tier values. It checks active history surfaces against the real viewport.
The [four-view Medium comparison](../research/software-tracing-budget/presets.md#motion-check)
covers 19 stationary regions and three more during motion. The wall and junction on the
balcony still exceed 5% against Full in the first 32 frames after stopping.

## 4. Release checks

- Reuse the same configuration in runtime, Debug Menu and later Editor. Support global and per-pass
  application, precise Custom detection, reset and save/reopen. Separate missing fields in old settings
  from an explicit selection. Test switching a preset after manual edits and loading a previous layout.
- Test live Low → High → Medium → Custom changes, scene transitions, resize, history invalidation,
  VRAM peaks and delayed resource release. Preserve inactive method overrides. Confirm the selected
  profile matches the actual resolved settings on the next frame and after restart.
- Run the 094 matrix plus rough and mirror materials. Verify monotonic costs beyond run-to-run spread,
  inspect temporal and spatial quality, and publish per-scene results and exceptions.
  Change the release default only after these checks and explicit selection.
