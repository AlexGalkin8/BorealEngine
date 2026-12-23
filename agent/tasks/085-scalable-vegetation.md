# 085 — Scalable animated vegetation and forest rendering

Status: planned research. Priority: P2 after the M7 wind and foliage baseline.
Dependencies: [084 shared wind](084-shared-wind.md),
[069 foliage layers](069-editor-terrain-layers.md), and the thin-foliage shading
baseline in the [environment backlog](Backlog.md#natural-environments-and-weather).

## Raster experiments

1. Establish an imported-tree baseline using the current foliage instancing
   path, with a fixed forest layout and camera path. Measure scaling by instance
   count, vegetation coverage, triangle count, shadow cost and memory. Determine
   whether the bottleneck is submission, vertex processing, alpha-test overdraw
   or shading. Inspect existing [Hi-Z culling](046-hiz-occlusion-culling.md)
   applicability before adding a foliage-specific GPU culling path.
2. Prototype a reusable trunk/branch/crown hierarchy with per-part pivots,
   parent-relative transforms and stiffness. Sample [084](084-shared-wind.md)
   once at the required animation granularity. Compare GPU-updated branch
   transforms with ordinary per-vertex deformation, keeping current and previous
   poses and conservative bounds. Use screen-space size or distance to simplify
   animation independently of geometric LOD (small branches near the camera,
   crown/trunk motion farther away, reduced or frozen animation at long range).
   Check transition continuity and shadow/motion consistency.
3. Evaluate part reuse and spatial grouping for GPU-driven submission. Use
   the Nanite Assemblies concept as a reference for shared branch geometry.
   First compare conventional mesh LODs and distant alpha-tested impostors,
   then consider a coverage-preserving voxel proxy for dense crowns if the
   previous representations lose silhouette or volume at a distance. Treat
   voxel shading and virtualized geometry as independent research.
4. Compare the imported baseline with [AMD's mesh-shader grass approach](https://gpuopen.com/learn/mesh_shaders/mesh_shaders-procedural_grass_rendering/)
   and the separate [GPU tree generation candidate](Backlog.md#natural-environments-and-weather).
   For trees, first validate a deterministic parametric trunk and branching
   model using an ordinary mesh or compute path; investigate Work Graphs with
   Mesh Nodes after querying capabilities. Compare the entire frame, including
   geometry generation or reuse across depth, G-buffer and shadows, rather
   than a standalone generation dispatch.

## Subsequent research

- **Animated forest RT.** After terrain and foliage visibility and a DXR
  baseline, compare standard instanced BLAS/TLAS and opacity testing with
  the NVIDIA Forest sample's per-part animation, geometry reuse, cluster
  acceleration structures (CLAS), partitioned TLAS (PTLAS) and opacity
  micromaps (OMM). Test feature support per adapter, SDK and driver. The
  sample documents preview API requirements, reduced forest density on
  Ampere/Ada, and a degraded mode with a regular TLAS. Establish ray/raster
  agreement, update, traversal and peak memory costs on a bounded patch
  before attempting a large forest. Compare with the existing tetrahedral-cage
  research separately. The raster and conventional tracing paths are fallbacks.
- **Vegetation authoring.** Provide the supported animation, LOD and geometry
  data to the [Vegetation Asset Editor](091-vegetation-asset-editor.md), which
  tracks seed-based tree asset generation and baking. Begin with one species
  and [Foliage Editor](090-foliage-editor.md) placement before extending to
  [Biome Editor](092-biome-editor.md) generation and large-world scaling.
  Use Epic's Procedural Vegetation Editor as an authoring reference.

## Acceptance criteria

- Compare a wind-animated imported forest, hierarchical animation and reduced
  animation LOD at matched planted locations, coverage and camera path. Include
  near, mid-range and distant views, strong gusts, camera cuts and transitions.
  Check coverage, silhouette, self-shadowing, motion vectors and TAA stability.
- Profile 1080p full-frame median and p95 times, animation, visibility,
  depth, G-buffer and shadows, CPU submission, geometry/animation data size
  and peak VRAM. Record the adapter and compare to the 16.67 ms target for
  RTX 3060. Choose each additional optimization based on these measurements.
- For conditional prototypes, document feature queries, input asset licenses,
  reproducing settings and comparable reference output. Record separately any
  unavailable GPU feature, failed test or quality/performance tradeoff.

## References

- [NVIDIA — DirectX 12 Forest Ray Tracing (HPG 2026)](https://github.com/nvpro-samples/dx12_forest_ray_tracing)
  and [implementation notes](https://github.com/nvpro-samples/dx12_forest_ray_tracing/blob/main/IMPLEMENTATION_NOTES.md).
- [NVIDIA — D3D12 clusters and partitioned TLAS whitepapers](https://github.com/NVIDIA-RTX/Whitepapers/blob/main/dx_clusters_and_ptlas/README.md).
- [Epic — Nanite Foliage](https://dev.epicgames.com/documentation/en-us/unreal-engine/nanite-foliage)
  (Assemblies, Voxels, Skinning and experimental Dynamic Wind).
- [AMD/Coburg — Real-Time GPU Tree Generation (HPG 2025)](https://gpuopen.com/download/Real-Time_GPU_Tree_Generation.pdf)
  and [Work Graphs with Mesh Nodes](https://gpuopen.com/learn/work_graphs_mesh_nodes/work_graphs_mesh_nodes-intro/).
- [Epic — Procedural Vegetation Editor](https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-vegetation-editor-in-unreal-engine).
