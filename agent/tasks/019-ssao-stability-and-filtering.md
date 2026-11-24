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
