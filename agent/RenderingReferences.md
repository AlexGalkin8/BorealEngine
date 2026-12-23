# Rendering and engine references

Use this list during BorealEngine research and planning. The project author
specifically requested Wicked Engine as a recurring reference alongside
Unreal Engine, Unity and Godot, with particular interest in the rendering
technology developed by Insomniac Games and Guerrilla.

## Engines with implementation references

| Engine | Useful topics | Starting sources |
|---|---|---|
| Wicked Engine | C++ and D3D12 graphics abstraction, HLSL, resource and descriptor lifetime, GPU-driven rendering, software and hardware tracing, terrain, grass and weather, editor and sample separation. Consult early when a comparable implementation is available. | [Source](https://github.com/turanszkij/WickedEngine), [C++ documentation](https://github.com/turanszkij/WickedEngine/blob/master/Content/Documentation/WickedEngine-Documentation.md), [devblog](https://wickedengine.net/blog.html), [release notes](https://turanszkij.itch.io/wicked-engine/devlog) |
| Unreal Engine 5 | Rendering architecture, material and editor tooling, virtual geometry, shadows, GI, atmosphere and profiling. | [Rendering documentation](https://dev.epicgames.com/documentation/en-us/unreal-engine/designing-visuals-rendering-and-graphics-with-unreal-engine), [graphics programming overview](https://dev.epicgames.com/documentation/en-us/unreal-engine/graphics-programming-overview-for-unreal-engine) |
| Unity | HDRP and URP, render passes, shader implementations, lighting, volumetrics and temporal algorithms. | [Graphics and SRP source](https://github.com/Unity-Technologies/Graphics) |
| Godot | C++ scene and renderer boundaries, RenderingDevice, import and LOD workflows, clustered lighting and editor tooling. | [Renderer architecture](https://docs.godotengine.org/en/stable/engine_details/architecture/internal_rendering_architecture.html), [source](https://github.com/godotengine/godot) |

### Wicked Engine reading list

- [Wicked Engine's graphics in 2024](https://wickedengine.net/category/devblog/2024/12/10/wicked-engines-graphics-in-2024/index.html).
  Read for the tiled forward renderer, compute and ray-tracing features,
  render scheduling, shadow atlas, dynamic wetness and GPU resources.
  Compare individual techniques with BorealEngine's deferred pipeline.
- [Budapest Graphics Forum 2026](https://wickedengine.net/category/devblog/2026/10/15/budapest-graphics-forum/index.html).
  A technical overview from the engine author with presentation slides.
- Use the C++ documentation to locate the current graphics device, renderer,
  shader and scene code for the exact feature being investigated.
  Check the source revision when using older devblog articles.

## Insomniac Games

Follow their production rendering, performance and content pipeline techniques.
Include published Nixxes engineering material for PC versions of their games.

| Publication | Relevance to BorealEngine |
|---|---|
| [Marvel's Spider-Man — A Technical Postmortem (GDC 2019)](https://www.gdcvault.com/play/1026496) | Large-scene rendering, lighting, streaming and asset scalability. |
| [Applied Mesh Analysis — Automating Distant-City LODs in Marvel's Spider-Man 2 (GDC 2024)](https://www.gdcvault.com/play/1034212/Applied-Mesh-Analysis-Automating-Distant) | Offline simplification, geometry analysis and authoring distant representations. Relevant to scene LOD and mesh tools. |
| [Marvel's Spider-Man Remastered — A PC Postmortem (Nixxes, GDC 2023)](https://gdcvault.com/play/1028914/Advanced-Graphics-Summit-Marvel-s) | D3D12 pipeline state management, memory management, ray tracing and device-removal diagnostics. |
| [Marvel's Spider-Man 2 — PC graphics and ray-tracing options (Nixxes, 2025)](https://blog.playstation.com/2025/01/29/marvels-spider-man-2-pc-features-and-ray-tracing-options-detailed-out-tomorrow/) | Production quality controls for RT reflections, interiors, shadows and ambient occlusion. Use for feature behavior and quality comparison. |
| [Recalibrating Our Limits — Lighting on Ratchet & Clank: Rift Apart (GDC 2022)](https://www.gdcvault.com/play/1027792/Recalibrating-Our-Limits-Lighting-on) | Lighting authoring, visual quality and production constraints. |
| [Procedural Cinematic Symbiotes in Marvel's Spider-Man 2 (GDC 2024)](https://gdcvault.com/play/1034487/Visual-Effects-Summit-Procedural-Cinematic) | Procedural effects authoring and real-time meshing of dynamic geometry. |
| [Real-time Lighting via Light Linked List (SIGGRAPH 2014)](https://advances.realtimerendering.com/s2014/index.html) | Earlier reference for assigning local lights to opaque and translucent surfaces and particles. Compare with modern tiled and clustered approaches. |

## Guerrilla / Decima

Follow the [Decima technology page](https://www.guerrilla-games.com/decima)
and developer publications, especially for natural environments and dense
scene rendering.

| Publication | Relevance to BorealEngine |
|---|---|
| [Nubis³ (SIGGRAPH 2023)](https://www.guerrilla-games.com/read/nubis-cubed) | Voxel clouds, ray-march acceleration, cloud modeling and lighting. Build on [natural environment work](tasks/Backlog.md#natural-environments-and-weather). |
| [Rendering Water in Horizon Forbidden West (SIGGRAPH 2022)](https://advances.realtimerendering.com/s2022/SIGGRAPH2022-Advances-Water-Malan.pdf) | Water surface deformation, breaking waves and art-directed water assets. Relevant after the [pond](tasks/039-level-population-tools.md#4-water). |
| [GPU-Based Procedural Placement in Horizon Zero Dawn (GDC 2017)](https://www.guerrilla-games.com/read/gpu-based-procedural-placement-in-horizon-zero-dawn) | GPU placement rules, vegetation density and artist control. Relevant to [foliage layers](tasks/069-editor-terrain-layers.md). |
| [Between Tech and Art — The Vegetation of Horizon Zero Dawn (GDC 2018)](https://media.gdcvault.com/gdc2018/presentations/gilbert_sanders_between_tech_and.pdf) | Vegetation shading, animation and artist workflows. Use with planned thin foliage transmission and wind. |
| [Adventures with Deferred Texturing in Horizon Forbidden West (GDC 2022)](https://www.guerrilla-games.com/read/adventures-with-deferred-texturing-in-horizon-forbidden-west) | Delayed material texturing for foliage and alpha-tested geometry. Compare after profiling the terrain and vegetation G-buffer cost. |
| [Decima Engine — Visibility in Horizon Zero Dawn (2017)](https://www.guerrilla-games.com/read/decima-engine-visibility-in-horizon-zero-dawn) | Compute visibility queries and instanced submission for dense terrain and vegetation. Compare with current GPU culling and [046](tasks/046-hiz-occlusion-culling.md). |
| [Decima Engine — Advances in Lighting and AA (SIGGRAPH 2017)](https://www.guerrilla-games.com/read/decima-engine-advances-in-lighting-and-aa) | Area-light approximation, atmospheric scattering, height fog and temporal AA. Relevant to outdoor lighting and motion tests. |

## Wind and scalable vegetation

| Reference | Relevance to BorealEngine |
|---|---|
| [NVIDIA DX12 Forest sample (HPG 2026)](https://github.com/nvpro-samples/dx12_forest_ray_tracing) · [implementation notes](https://github.com/nvpro-samples/dx12_forest_ray_tracing/blob/main/IMPLEMENTATION_NOTES.md) | GPU wind grid, local emitters, plant deflection, hierarchical animation and LOD. Study the portable wind and raster concepts in [084](tasks/084-shared-wind.md) and [085](tasks/085-scalable-vegetation.md). For later RT research, compare CLAS, PTLAS and OMM with standard acceleration structures. |
| [NVIDIA — D3D12 clusters and partitioned TLAS](https://github.com/NVIDIA-RTX/Whitepapers/blob/main/dx_clusters_and_ptlas/README.md) | API details and feature requirements for the animated forest RT experiment. |
| [AMD — Real-Time GPU Tree Generation (HPG 2025)](https://gpuopen.com/download/Real-Time_GPU_Tree_Generation.pdf) · [Mesh Nodes introduction](https://gpuopen.com/learn/work_graphs_mesh_nodes/work_graphs_mesh_nodes-intro/) | Parametric branch and leaf generation, GPU work scheduling and mesh output. Compare with imported tree geometry after checking Work Graphs and Mesh Nodes support. |
| [AMD — Procedural grass rendering](https://gpuopen.com/learn/mesh_shaders/mesh_shaders-procedural_grass_rendering/) | Curve-based grass generation, wind and patch-level LOD. Start with the indexed-instancing reference and compare matched grass coverage. |
| [Epic — Nanite Foliage](https://dev.epicgames.com/documentation/en-us/unreal-engine/nanite-foliage) | Reusable geometric parts, voxel representation for aggregate silhouettes, skeletal animation and dynamic wind. An experimental UE feature and a reference for [085](tasks/085-scalable-vegetation.md). |
| [Epic — Procedural Vegetation Editor](https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-vegetation-editor-in-unreal-engine) | Parameterized growth, procedural shaping, leaf distribution and reusable vegetation assets. Relevant to future vegetation authoring after [069](tasks/069-editor-terrain-layers.md). |

## Shader compilation and pipeline caching

| Reference | Relevance to BorealEngine |
|---|---|
| [Wicked Engine shader compiler](https://github.com/turanszkij/WickedEngine/blob/master/WickedEngine/wiShaderCompiler.cpp), [offline compiler](https://github.com/turanszkij/WickedEngine/blob/master/WickedEngine/offlineshadercompiler.cpp) and [2024 graphics devblog](https://wickedengine.net/category/devblog/2024/12/10/wicked-engines-graphics-in-2024/index.html) | Compile inputs, dependency metadata, explicit variant enumeration and low-priority PSO warm-up using driver caching. |
| [Unreal shader development](https://dev.epicgames.com/documentation/en-us/unreal-engine/shader-development-in-unreal-engine), [DDC](https://dev.epicgames.com/documentation/unreal-engine/using-derived-data-cache-in-unreal-engine) and [PSO precaching](https://dev.epicgames.com/documentation/unreal-engine/pso-precaching-for-unreal-engine) | Shader artifact reuse, typed combinations, asynchronous warm-up and missed/late requests. |
| [Unreal bundled PSO caches](https://dev.epicgames.com/documentation/en-us/unreal-engine/manually-creating-bundled-pso-caches-in-unreal-engine) and [Unity GraphicsStateCollection](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/Experimental.Rendering.GraphicsStateCollection.html) | Portable pipeline identity, observed PSO collection and replay in [086](tasks/086-pso-recorder.md). |
| [Unity shader compilation](https://docs.unity3d.com/6000.0/Documentation/Manual/shader-compilation.html) and [variant stripping](https://docs.unity3d.com/6000.0/Documentation/Manual/shader-variant-stripping.html) | Compile cache and filtering of cooked shader variants while preserving runtime-selectable features in [087](tasks/087-shader-permutation-stripping.md). |
| [Godot pipeline compilation](https://docs.godotengine.org/en/stable/tutorials/performance/pipeline_compilations.html) | Precompilation, ubershaders and background specialization as references for avoiding first-use hitches. |

## Applying the references

- Search relevant source code and public technical presentations when planning
  a rendering feature, choosing an architecture or investigating a bottleneck.
- Record the source revision or publication date, the relevant algorithm and
  its input, output and platform requirements. Separate observed production
  features from documented implementation details.
- Compare with the engine's current code and select the smallest applicable
  experiment. Check the license and attribution requirements for any borrowed
  implementation, shader or asset.
- Establish a quality and performance baseline using the
  [comparison procedure](tasks/064-editor-render-comparison.md).
  Track accepted experiments in the [backlog](tasks/Backlog.md).
