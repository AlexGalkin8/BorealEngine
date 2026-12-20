# 065 — Pixel inspector

Status: planned. Priority: P1. Stage: E6.

## Starting point

[ViewportPick](../../engine/include/engine/render/renderer.h) identifies an actor
and node. [DeferredRenderer](../../engine/source/render/source/deferredrenderer.cpp)
also has depth, G-buffer data and lighting targets. Inspect a single pixel
on demand while keeping selection unchanged.

## Steps

1. Use the [viewport coordinate mapping](063-editor-camera-bookmarks.md) to
   pin a render pixel. Record its frame, view, resolution and camera matrices.
   Decode linear depth, world position, world normal, albedo, metallic,
   roughness, AO, emissive and motion vectors. Label units and color spaces.
2. Add mesh and material IDs, direct, indirect and specular contributions,
   linear HDR and final display color where available. Identify the source
   pass and distinguish opaque surface data from the composited result.
   Mark missing channels, uncovered pixels and disabled passes explicitly.
3. Gather values before source reuse. Use centrally managed readback buffers
   and consume results asynchronously after the producing queue completes.
   Discard stale requests after resize or scene change. Keep GPU work opt-in.

## Acceptance criteria

- Check a wall, metallic sphere, emissive panel and background against the
  same frame in RenderDoc. Document tolerances for packed or derived values.
- Verify the sample after scaling the viewport. Move the camera while a
  request is pending and confirm the values carry the original frame ID.
- Exercise rapid clicks, resize, level switch and closing the panel with the
  D3D12 debug layer. Verify no per-click GPU idle wait or idle readback passes.
