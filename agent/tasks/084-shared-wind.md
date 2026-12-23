# 084 — Shared wind for natural environments

Status: planned. Priority: P1 for M7. See the
[environment backlog](Backlog.md#natural-environments-and-weather).

## Starting point

The [foliage layer](../../engine/include/engine/scene/foliage.h) stores an
imported model and instances with position, scale and yaw. The renderer
[prepares those instances](../../engine/source/render/source/rendermeshcache.cpp)
and uses the [shared foliage transform](../../engine/shaders/foliage/foliage_transform.hlsli)
in its geometry passes. The [foliage motion path](../../engine/shaders/geometry/mesh_motion.hlsli)
uses the current world position with the previous view-projection matrix.
There is no time-dependent deformation in this path. Particles are planned
in [034](034-cpu-particles.md); volumetric clouds are an environment candidate.

## Scope and sequence

1. Define a scene wind contract with a world-space velocity in m/s, sampled as
   `SampleWind(worldPosition, time)`. Include global direction and speed,
   bounded gust amplitude and frequency, height-dependent velocity and
   spatially coherent turbulence. Begin with a shared constant buffer and
   deterministic analytic sampling. Use the same parameters and simulation
   clock for CPU and GPU consumers, including pause and level transitions.
   Default old levels to calm conditions.
2. Add imported-grass bending and simple tree sway to the indexed foliage
   path. Author root/pivot, bend weight, flexibility and response parameters
   per asset or layer. Keep the roots attached to the terrain, use stable
   instance seeds, and adjust normals and tangents for the deformation.
   Reuse the same deformed positions for depth prepass, G-buffer and all
   applicable shadow passes. Evaluate both current and previous wind state
   for motion vectors. Invalidate history on discontinuities and account for
   maximum displacement in bounds, culling and any cached shadow geometry.
3. Add local wind zones (position, extent, direction, strength and smooth
   falloff) and debug visualization of the field. Compare analytic evaluation
   with a low-resolution world-space XZ velocity texture plus altitude profile
   if zone count or repeated sampling becomes costly. If a compute-updated
   field is selected, interpolate between updates, preserve previous field
   samples for motion vectors, and handle resource synchronization and lifetime.
   A fluid solver is a later research option for obstacle interaction.
4. Expose the global controls, zones and consumer influence settings in the
   [Environment Editor](088-environment-editor.md). Save and reopen them with
   the scene/profile, with a stable seed and undoable editor changes. Connect
   [Vegetation Asset Editor](091-vegetation-asset-editor.md) species wind-response
   parameters and preview through [Foliage Editor](090-foliage-editor.md).
5. Connect additional consumers as their systems become available:

   | Consumer | Response to the shared wind |
   |---|---|
   | Grass | Anchored bending, gust waves moving through patches, distance-dependent animation detail. |
   | Trees | Trunk and crown sway, with later hierarchical branch animation in [085](085-scalable-vegetation.md). |
   | [Particles](034-cpu-particles.md) | Approach local air velocity through a time-step-stable drag model. Preserve particle-specific gravity, lifetime and drag. Test smoke, dust and leaves. |
   | Volumetric clouds | Advect weather/density coordinates using wind at cloud altitude, integrate displacement over time, and keep cloud shadows and temporal reprojection aligned. |
   | Water | Optionally drive surface ripples and their direction, independently of authored river flow. |

   Terrain and foliage visibility in the ray scene remains a prerequisite for
   matching moving raster geometry in traced GI and reflections. Test that
   extension with the related [RT research](Backlog.md#natural-environments-and-weather).

## Acceptance criteria

- In a 64 m or 128 m BorealTerrain reference scene, show a grass patch and a
  tree responding coherently to the same wind. Calm, directional wind, a
  changing gust and a local zone are repeatable under the same seed and clock.
  Check root stability, shading and continuity during parameter changes.
- With a stationary camera and then in motion, capture depth, G-buffer,
  shadows and motion vectors in RenderDoc. Compare the silhouettes, verify
  previous-frame deformation with a static camera, and check TAA for trailing
  and flicker. Exercise frustum edges, maximum gust, pause, reload and reset.
- Verify scene persistence and undo, and check that old levels remain calm.
  For each later consumer, extend the fixture and verify direction, altitude
  response, speed and stable motion across time steps and wind changes.
- Measure wind off, global analytic wind and local-wind variants at matched
  placement, density, lighting and camera path in 1080p. Record median and
  p95 GPU time for the wind update (if present), depth, G-buffer, shadows and
  each active consumer; include CPU cost, VRAM and full-frame time. Compare
  against the 16.67 ms RTX 3060 target and record the actual adapter. Use
  the results to choose update frequency, field resolution and animation LOD.

## References

- [Guerrilla — Between Tech and Art: The Vegetation of Horizon Zero Dawn](https://media.gdcvault.com/gdc2018/presentations/gilbert_sanders_between_tech_and.pdf)
  and [AMD — procedural grass](https://gpuopen.com/learn/mesh_shaders/mesh_shaders-procedural_grass_rendering/)
  for lightweight procedural grass motion and authorable response.
- [NVIDIA DX12 Forest — implementation notes, section E](https://github.com/nvpro-samples/dx12_forest_ray_tracing/blob/main/IMPLEMENTATION_NOTES.md#e-gpu-2d-wind-velocity-solver)
  for the GPU wind grid, local emitters, plant response, dust and water
  consumers. Evaluate the portable wind module independently of the RT demo.
- [Epic — Nanite Foliage and Dynamic Wind](https://dev.epicgames.com/documentation/en-us/unreal-engine/nanite-foliage)
  for per-bone response groups, animation bounds and distance-based updates.
