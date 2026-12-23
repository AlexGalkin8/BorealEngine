# 089 — Weather Presets, transitions and Weather Map Editor

Status: planned. Priority: P2 for E8/M7, after the initial
[Environment Editor (088)](088-environment-editor.md). A first preset can use
existing supported settings. Regional weather depends on the cloud, wind and
precipitation systems in the [environment backlog](Backlog.md#natural-environments-and-weather).

## Steps

1. Define reusable Weather Presets for clear, overcast, storm, fog and snow
   conditions, referencing the supported environment parameters. Author target
   values, transition duration and easing. Provide instant preview, transition
   preview, scrub and reset controls inside the Weather tab of 088. Keep daily
   time-of-day curves as the base and define weather modifiers and level
   overrides with deterministic precedence. Interpolate continuous values;
   handle discrete modes and temporal history at appropriate transitions.
2. Add a top-down Weather Map Editor for bounded world regions. Define explicit
   world origin, extent, resolution and channels for cloud coverage/type and
   regional weather weights. Add paint, erase, fill, brush falloff, mask and
   zone previews, and region selection. Support import/export of maps with
   documented channel semantics and coordinates. Treat wind-local zones as
   references to the shared wind system, with their own editable spatial data.
3. Persist named presets and authorable map assets with references from the
   Environment Asset or level. Record each stroke and region edit as an
   undoable action. Preserve the authored weather map while the runtime
   simulates advection or transitions, using explicit preview/reset controls.
4. Connect supported precipitation and wetness, snow, fog and cloud-shadow
   systems. Preview regions and blend boundaries with a world-space overlay.
   Expose density, shadow/transmittance and wind overlays and per-effect timings
   through the shared rendering diagnostics. Evaluate bounded map update and
   memory costs before expanding map size.

## Acceptance criteria

- Create clear, overcast and storm presets. Preview a timed clear-to-storm
  transition and interruption by a new preset, then replay it with the same
  clock and seed. Check supported cloud, lighting, wind and precipitation
  responses, stable midpoint values, history, and midnight crossing.
- Paint two regions and a gradual weather boundary over a 64 m or 128 m
  terrain fixture. Align the top-down overlay, cloud coverage and applicable
  cloud shadows/precipitation to the declared world mapping. Test erase,
  fill, undo/redo, reset, save/reload and switching between levels.
- Validate references and package the preset and map with the level. Match
  the effective weather in Editor and Play/Deploy at a reproducible time.
  Report any effect whose renderer is pending and measure active map/transition
  cost, memory and GPU pass timings at 1080p during motion.
