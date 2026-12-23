# 088 — Environment Editor and reusable Environment Assets

Status: planned. Priority: P1 for E8 and M7.
Dependencies: the relevant slices of [053 history](053-editor-edit-history.md),
[057 asset validation](057-editor-asset-validation.md),
[068 lighting editing](068-editor-lighting.md) and the corresponding
[environment rendering systems](Backlog.md#natural-environments-and-weather).
The first asset workflow can start with the existing HDR lighting path.

## Starting point

The [workspace](../../editor/source/editorworkspace.cpp) imports HDR files into
the project and exposes environment, directional-light and fog properties.
The [scene](../../engine/include/engine/scene/scene.h) and
[level writer](../../editor/source/levelstorage.cpp) currently store the HDR
environment path and individual scene settings. Reusable atmospheric profiles,
time-of-day curves and a unified weather authoring window are planned.

## Scope

Create a dedicated dockable Environment Editor with live scene-viewport preview.
Reuse the lighting controls and renderer-facing settings from 068. Enable
parameters as their runtime implementations become available and indicate
unsupported effects explicitly.

| Tab | Authorable parameters |
|---|---|
| Time of Day | 0–24 h clock, pause/play, cycle speed, editable sun and moon paths and a daily timeline with parameter curves. |
| Atmosphere | Rayleigh and Mie scattering, ozone/absorption, atmospheric density and supported scale-height and scattering parameters, with physical units and validated ranges. |
| Clouds | Cloud coverage, base altitude, thickness, density, cloud type and cloud-shadow settings. |
| Wind | Direction, speed, gust strength/frequency, turbulence, altitude response, local wind zones and consumer influence from [084](084-shared-wind.md). |
| Weather | Precipitation, snow, fog and active weather state/transition from [089](089-weather-editor.md). |
| Lighting | Sun and moon intensity/color, sky contribution, HDR environment and rotation, IBL intensity, update policy and exposure preview. |

## Steps

1. Introduce a versioned Environment Asset containing reusable environment
   settings and references to dependent HDRs, textures and curves. Define a
   single effective runtime settings model shared by Editor and Play/Deploy.
   A level references an asset and may hold explicit local overrides and
   spatial zones. Provide create, assign, duplicate, edit shared asset, revert
   override and save operations with clear ownership and dirty state. Keep
   legacy inline level values readable and preserve their rendered appearance.
   Add the asset type to project browsing, validation and dependency staging.
2. Build the editor shell and the first Time of Day, Lighting and Wind controls
   on the available renderer contracts. Add atmosphere and cloud controls as
   their corresponding implementations arrive. Keep the directional light,
   visible sun/moon, shadows, sky lighting, IBL and reflections consistent
   when the clock or profile changes. Avoid rebuilding expensive LUTs or IBL
   for unrelated settings; expose current update status and profile the cost.
3. Add a 24-hour timeline with scrub, play/pause, day length and editable
   curves for supported continuous parameters. Provide deterministic time
   input and cyclic interpolation across midnight. Reuse suitable curve UI
   from [070 Sequencer](070-editor-sequencer.md) if available; the environment
   clock is a reusable daily cycle. Distinguish temporary time preview from
   saved profile and level overrides.
4. Connect [089](089-weather-editor.md) for weather states and painted maps.
   Use the shared simulation clock for wind, clouds and precipitation.
   Reuse [061 profiling](061-editor-render-settings.md) and [066 debug views](066-editor-debug-views.md)
   to inspect wind vectors/zones, cloud density and shadows, atmosphere LUTs
   and GPU timing for sky, atmosphere, clouds, IBL and weather effects.

## Acceptance criteria

- Convert a legacy HDR-lit level to an Environment Asset without changing its
  initial appearance. Reuse the asset in two levels, change one level override,
  and verify save/reopen, undo, project relocation, dependency validation and
  Deploy. Verify shared asset edits and local overrides have the expected scope.
- Scrub dawn, noon, sunset and midnight and play a full day at a fixed camera.
  Check cyclic interpolation, shadow direction, sun/moon and reflection
  alignment, IBL freshness, exposure and temporal stability for active effects.
- Manipulate wind, atmosphere and cloud controls supported by the renderer;
  verify responsive viewport changes and reproduce the same state in Play.
  Exercise unsupported features, invalid parameters, preview cancellation and
  level switching. Confirm temporary debug controls do not alter saved assets.
- Record update frequency and GPU times of each active environment effect,
  median/p95 full-frame time and peak memory at 1080p. Use the 16.67 ms RTX 3060
  project target and record the actual adapter. Measure editor responsiveness
  and Release runtime costs separately.
