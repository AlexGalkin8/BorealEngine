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

- Select Raster or Compute in Render → Passes → SSAO. The sample settings
  can also select compute with `{ "ambient_occlusion": "compute" }` in the
  renderer section.
- Both modes share the 32-probe kernel in
  [ssao_sampling.hlsli](../../engine/shaders/ssao_sampling.hlsli) and the
  depth- and normal-aware filter in
  [ssao_filter.hlsli](../../engine/shaders/ssao_filter.hlsli).
- The compute pass allocates two R32_FLOAT targets through FrameTargetResize.
  The first dispatch produces raw visibility and the second filters it. Both
  use 8 × 8 groups on the direct queue. A UAV-to-SRV transition makes each
  result readable by the following pass.
- Both modes use R32_FLOAT targets and the same viewport edge fade.
  Raster writes render targets, and compute writes UAVs.

Debug x64 readback on test_pbr_material verified Raster → Compute → Raster
at 1280 × 720 and after resizing to 641 × 359. The filtered R32_FLOAT targets
matched texel for texel at the default framing and with geometry clipped by
the viewport. D3D12 GPU-based validation reported no errors.
The compute filter now caches a 12 × 12 tile of visibility, world positions,
and normal data per 8 × 8 group. After introducing the tile, the maximum
absolute raster/compute difference across the same checks was 1.1e-6.

An isolated 1920 × 1080 compute blur benchmark on the RTX 3070 Ti Laptop GPU
measured median GPU times of 0.357 ms with direct texture reads and 0.336 ms
with the shared tile. Each of three Debug x64 runs used 32 samples per variant
with GPU-based validation disabled. Broader camera-motion testing is pending.
