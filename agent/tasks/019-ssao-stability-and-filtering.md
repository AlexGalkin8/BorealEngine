# 019. Improve SSAO stability and filtering

Status: Open

The current world-oriented sampling kernel reduces changes during camera roll,
but translation still changes the result where depth visibility changes. The raw
mask also shows edges from individual depth samples.

- Reproduce the artifacts with fixed camera poses and a repeatable camera pan.
  Use the material spheres and a dielectric plane with an object resting on it.
- Compare AO at reprojected points that remain visible in both frames. Track
  silhouette and viewport-edge changes separately from stable contact regions.
- Evaluate depth- and normal-aware filtering. Tune radius and bias against
  contact loss, halos and self-occlusion. Evaluate temporal accumulation only
  if spatial filtering leaves visible flicker.
- Keep background visibility at 1 and verify that only diffuse IBL is modulated.
- Capture before and after masks and final frames. Record AO GPU time at 1080p
  and document the remaining screen-space limitations.

## Compute implementation

- Shader template: [ssao_compute.hlsl](../../engine/shaders/ssao_compute.hlsl).
  It assumes full-resolution inputs and output, dispatches in 8 by 8 groups,
  and writes neutral visibility for the initial dispatch smoke test.
- `ComputeAmbientOcclusionPass` implements `IAmbientOcclusionPass` and allocates
  a scalar R32_FLOAT output through `FrameTargetResize`.
- To run the compute pass, add `{ "ambient_occlusion": "compute" }` to the
  renderer settings in `data/settings.json`. Raster SSAO is the default.
- The pass binds depth at t0, world normals at t1, the visibility UAV at u0,
  and the two camera matrices at b0. It dispatches
  `(width + 7) / 8` by `(height + 7) / 8` groups and transitions visibility from
  UAV to SRV before deferred lighting or the AO debug view reads it.
- The pass runs on the direct queue so G-buffer production, dispatch, and
  visibility consumption use the same submission order.
- Implement the sampling kernel together, then compare the compute mask with
  the raster mask.

The RHI caches compute PSOs and supports compute root constants, descriptor
tables and dispatch. The backend validates typed UAV store support when creating
a single-mip 2D color texture with unordered access.

The Debug x64 readback on `pbr_materials_test` verified visibility of 1.0 in
all texels at 1280 × 720 and after resizing to 641 × 359. D3D12 GPU-based
validation reported no errors. The raster mask matched the prior pass-lifecycle
capture byte for byte.
