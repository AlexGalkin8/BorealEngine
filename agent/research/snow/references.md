# Snow references

[Study](research.md) / [Rendering reference guide](../../RenderingReferences.md)

## Primary material

- [David / @wobsobby, How to create realistic snow](https://x.com/wobsobby/status/2137306964044697632), published 2026-12-27 at 21:57 UTC. The 39.2 s clip was sampled through the original player. Timestamps cover the picture and on-screen captions. The post supplies the effect vocabulary and links to the demo and source.
- [Interactive snow demo](https://dxu.github.io/wobble-fx/snow/), checked on 2026-12-28 in the Phone preset. Verified the layer controls and the Deformation/Refill dependency.
- [Pinned source tree](https://github.com/dxu/wobble-fx/tree/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow), Three.js r187. The deployed demo's revision was not confirmed. [Original pipeline diagrams](images/pipelines.md) are based on source inspection.

## Source code

| Source at the pinned revision | Evidence |
| --- | --- |
| [README](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/README.md#L23), [published timings](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/README.md#L85), [quality presets](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/quality.mjs#L21) | Layers, whole-demo author timings and quality settings. |
| [Lab wiring](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/lab.mjs#L33), [fixed clock](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/main.mjs#L267) | Near/far map sizes and layer update cadence. |
| [Track math](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/tracks.mjs#L12), [schedule](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/tracks.mjs#L188), [field](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/field.mjs#L11), [render targets](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/pass.mjs#L29) | Stamping, compaction, refill, storage and dirty regions. |
| [Drifts](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/drifts.mjs#L7), [ground](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/ground.mjs#L13), [map lookup](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/reading.mjs) | Procedural relief, nested grids and blended field sampling. |
| [Light and glow](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/light.mjs#L10), [sky halo](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/world/sky.mjs#L212), [presets](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/world/lights.mjs) | Directional visibility, sky openness, transmission and angular optics. |
| [Boughs](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/world/bough.mjs#L11), [spruce](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/world/spruce.mjs#L190), [forest](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/world/forest.mjs), [ball](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/world/ball.mjs) | Receiver-specific coverage and shedding. |
| [Crystal atlas](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/crystals.mjs#L11), [microgeometry](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/stars.mjs#L13), [point glints](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/sparkle.mjs#L30) | Separate normal detail, actual geometry and facet-tested highlights. |
| [Powder sources](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/powder/grains.mjs#L9), [atlas](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/powder/grid.mjs#L9), [solver](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/powder/flow.mjs#L28), [cloud](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/powder/cloud.mjs#L13) | Particle injection, grid transport, pressure solve and lower-resolution rendering. |
| [Flakes](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/flakes.mjs#L21), [spindrift](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/snow/stream.mjs#L6), [picture](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/docs/picture.mjs) | Airborne rendering and postprocessing. |
| [Snow MIT license](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/LICENSE), [third-party credits](https://github.com/dxu/wobble-fx/blob/23a6b012003b0ae1994ba65cafcb7a7c25182bf7/snow/README.md#credits) | Preserve notices for any future substantial code reuse. Papers, talks and the video retain their own terms. |

## Comparisons

| Source | Supported comparison and limits |
| --- | --- |
| [Barré-Brisebois, Deformable Snow Rendering in Batman: Arkham Origins, GDC 2014](https://www.slideshare.net/slideshow/gdc2014-deformable-snow-rendering-in-batman-arkham-origins/32839706) | Author slides on runtime heightmaps, console relief mapping and PC tessellation. |
| [Rise of the Tomb Raider, SIGGRAPH 2015](https://history.siggraph.org/wp-content/uploads/2022/10/2015-Talks-Michels_Labs-R_D-Rendering-Techniques-in-Rise-of-the-Tomb-Raider.pdf#page=1) and [NVIDIA's PC guide](https://www.nvidia.com/en-gb/geforce/news/rise-of-the-tomb-raider-graphics-and-performance-guide/) | The abstract documents compute deformation and tessellation. The guide describes adaptive LOD and variable track width/depth. |
| [Losasso and Hoppe, Geometry Clipmaps, SIGGRAPH 2004](https://hhoppe.com/proj/geomclipmap/) | Nested grids for geometry LOD and incremental cache refills. |
| [Deliot and Belcour, HPG 2023](https://arxiv.org/abs/2306.05051) and [Zirr and Kaplanyan, I3D 2016](https://research.nvidia.com/sites/default/files/pubs/2016-02_Real-time-Rendering-of/ZirrKaplanyan_MultiscaleI3D2016.pdf#page=1) | Footprint-aware glint statistics and subpixel filtering. |
| [Wicked Engine graphics, 2024](https://wickedengine.net/category/devblog/2024/12/10/wicked-engines-graphics-in-2024/index.html) | Directional precipitation exposure for rain wetness, relevant to snow cover. |
| [Unreal Engine 5.9 Runtime Virtual Texturing](https://dev.epicgames.com/documentation/unreal-engine/runtime-virtual-texturing-in-unreal-engine) | Landscape and world-height cache. The documentation limits use with frequently changing contributors. |
| [Unity 6 CustomRenderTexture](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/CustomRenderTexture.html) and [Godot stable, Using Viewports](https://docs.godotengine.org/en/stable/tutorials/rendering/viewports.html) | Double-buffered shader updates and offscreen raster primitives. |
| [Guerrilla/Nixxes, Horizon Zero Dawn Remastered, 2024](https://blog.playstation.com/2024/10/17/horizon-zero-dawn-remastered-a-deep-dive-into-its-enhancements/) | Confirms expansion of deformable snow beyond The Frozen Wilds. Implementation and timing are undisclosed. |
| [Crane, Llamas and Tariq, GPU Gems 3, Chapter 30](https://developer.nvidia.com/gpugems/gpugems3/part-v-physics-simulation/chapter-30-real-time-simulation-and-rendering-3d-fluids) | Grid advection, pressure projection and depth-bounded volume rendering. |
| [Stomakhin et al., A Material Point Method for Snow Simulation, SIGGRAPH 2013](https://www.disneyanimation.com/publications/a-material-point-method-for-snow-simulation/) | Elasto-plastic snow with particle/grid transfers and contact. |

## Boreal project context

- [Snow backlog](../../tasks/Backlog.md#natural-environments-and-weather)
- [Heightmap terrain](../../tasks/033-heightmap-terrain.md) and [terrain and foliage layers](../../tasks/069-editor-terrain-layers.md)
- [CPU particles](../../tasks/034-cpu-particles.md), [shared wind](../../tasks/084-shared-wind.md) and [weather editor](../../tasks/089-weather-editor.md)
- [Repeatable render comparison](../../tasks/064-editor-render-comparison.md)
