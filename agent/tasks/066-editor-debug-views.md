# 066 — Geometry, material and rendering cost views

Status: planned. Priority: P1. Stage: E6.

## Starting point

The shared [debug view list](../../engine/include/engine/render/renderer.h)
already includes world normals, reflection sources, GI probes and shadow
visibility. Extend it in stages. Reuse [pass diagnostics](061-editor-render-settings.md)
to show the active method and any unavailable data.

## Steps

1. Add wireframe and transformed bounds for selected objects, then visual
   guides for vertex normals and tangents. Match visible geometry and depth
   for solid overlays. Include a legend for the active coordinate space.
2. Add UV checker, texel density, LOD, sampled mip level and emissive-only
   views. Identify the material slot, texture and UV set for texture metrics.
   Label any estimated mip values and distinguish missing textures.
3. Add overdraw and light complexity heatmaps. Define the counted fragments
   or lights and show the numeric range. Expose BVH bounds by level and a
   ray traversal heatmap for supported paths. Collect per-ray work only on
   request and identify the ray type and aggregation per pixel.

## Acceptance criteria

- Check bounds and vector guides after nonuniform scale and node rotation.
  Compare wireframe coverage with the depth prepass and G-buffer after resize.
- Verify UV and mip changes on a textured plane at two distances. Check
  emissive isolation in Cornell Box and light overlap in `many_lights`.
- In Intel Sponza, verify heatmap counts against a small controlled workload,
  record GPU and memory overhead, then return to Final. Confirm diagnostic
  draws and writes stop and the normal image recovers after history warm-up.
