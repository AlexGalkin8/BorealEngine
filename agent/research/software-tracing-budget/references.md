# Software tracing cost and reconstruction references

Reviewed on 2026-12-29 for [the Sponza study](research.md). These are algorithm and test references.
No vendor code or assets were imported. Check redistribution terms separately if a prototype needs external code.

## Trace density and reconstruction

- [Wicked Engine, rtreflectionCS.hlsl, master, lines 25–45](https://github.com/turanszkij/WickedEngine/blob/master/WickedEngine/shaders/rtreflectionCS.hlsl#L25-L45).
  A screen jitter selects the source pixel within a reduced-resolution footprint. A depth and roughness
  test can bypass reflection tracing. The relevant experiment is coordinated sampling of the receiver and
  guides. Boreal already rotates representatives in Adaptive mode. Its fixed Half path uses cell centers.
  The source uses a different tracing backend. It gives no timing prediction for software BVH traversal.
- [Unity HDRP 14, Screen Space Reflection and ray-traced reflection overrides](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@14.0/manual/Override-Screen-Space-Reflection.html).
  Performance mode exposes the choice between one ray per pixel and one per four pixels. Smoothness and
  fade control the transition. Compare the cost of the entire reflection signal, including its denoiser.
- [Godot stable, SSIL half size](https://docs.godotengine.org/en/stable/classes/class_projectsettings.html#class-projectsettings-property-rendering-environment-ssil-half-size).
  SSIL can use reduced resolution and reconstruction. The documented risks include missing small detail and
  bright outlines. This is a screen-space example. Check disocclusions, lamp chains and balcony rails in Boreal.
- [Epic, Lumen Performance Guide, UE 5.9](https://dev.epicgames.com/documentation/unreal-engine/lumen-performance-guide-for-unreal-engine?lang=en-US).
  Dedicated reflection rays can be restricted by roughness. The alternative lighting representation matters.
  Cutting off rays without a plausible replacement would remove reflected energy under the Sponza arches.
- [AMD FidelityFX SSSR 1.5, tile classification](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/stochastic-screen-space-reflections/).
  Previous luminance variance can raise the number of rays in a quad. A compact ray list and the set of
  tiles to denoise serve different purposes. This suggests a bounded list of corrections after a cheap base
  trace. Boreal's FidelityFX traversal option alone does not establish that it runs the full adaptive SDK path.
- [NVIDIA NRD v4.18.0, integration and reduced resolution](https://github.com/NVIDIA-RTX/NRD/blob/v4.18.0/README.md#interaction-with-upscaling-dlssfsrxesstaau).
  Trace density and denoise resolution are separate controls. For a fixed half-width and half-height
  input, downsample the guides at the same sample positions and keep full-resolution guides for resolve.
  A checkerboard signal packed horizontally with half-height guides can give the same number of input rays
  with twice as many denoised pixels. Measure that extra cost. No checkerboard benefit was measured here.

## Secondary lighting and scaling

- [NVIDIA, real-time path tracing performance white paper, main](https://github.com/NVIDIA-RTX/Whitepapers/blob/main/pt_performance_whitepaper/README.md).
  Its discussion of secondary material cost, path length and cache fallback applies at the algorithm level.
  Hardware traversal and shader scheduling guidance does not establish a speedup for Boreal's compute tracer.
- [NVIDIA SHaRC, integration guide, main](https://github.com/NVIDIA-RTX/SHARC/blob/main/docs/Integration.md).
  Compare update, resolve and query cost against the path segments saved. World-space history needs
  validation under changing illumination. Retain the hit's individual view-dependent BRDF and handle cache
  misses explicitly. This is a longer-term option if fixed budgets and reconstruction fall short.
- [Nixxes, PC performance tuning](https://support.nixxes.com/hc/en-us/articles/48534790169619-PC-performance-tuning).
  Target frame rate and internal resolution are distinct controls. Keep the output fixed during preset
  validation. Consider a dynamic controller only after fixed profiles have known costs and stable history.

Rolling documentation and master/main links were inspected on the date above. Versioned SDK documents
are identified separately. Studio talks without transferable algorithm or timing evidence were excluded.
