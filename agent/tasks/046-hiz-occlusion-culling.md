# 046 — Prototype Hi-Z occlusion culling

Status: planned. Depends on the reference depth-pyramid work in
[task 044](044-spd-hiz-sssr.md).

## Scope

Prototype conservative GPU occlusion culling for opaque mesh instances before
G-buffer submission. Keep the unculled path available for comparison. Start
with the current frame's opaque depth prepass as the occluder source. Keep
previous-frame depth, culling the prepass itself, and shadow culling for
separate experiments.

## Plan

1. Capture the current submission path at 1920×1080 with an occlusion-heavy
   scene and an open scene. Record candidate and submitted draws, triangles,
   CPU submission time and GPU depth/G-buffer time with a fixed camera path.
2. Build a conservative farthest-depth pyramid. Use max for standard Z and
   min for reversed Z. Preserve uncovered pixels and all texels at odd edges.
   Reuse task 044's downsampling infrastructure where compatible. Keep the
   reduction contract separate from the nearest-depth SSSR pyramid.
   Reuse the validated Enhanced Barriers path from task 044 when supported.
   Verify the final Hi-Z read by the culling dispatch and synchronize the
   generated draw arguments before indirect execution.
3. Project conservative instance bounds and test every cell overlapped at the
   chosen mip. Keep near-plane intersections and uncertain tests visible.
   Feed visibility into a GPU-driven draw path without synchronous CPU
   readback. Preserve the prepass LOD and depth-equality behavior.
4. Add a debug toggle and counters for candidates, culled instances and
   submitted draws. Compare coverage and depth with culling disabled,
   including resize, near-plane intersections, moving occluders, camera
   cuts and fast pans.

## Acceptance criteria

- Visible opaque geometry matches the baseline in the reference captures.
  Objects entering the view and objects behind gaps in occluders stay visible.
- Record median and p95 for Hi-Z construction, culling, draw preparation,
  depth and G-buffer GPU time, plus CPU submission time and draw counts.
  Compare total cost in both scenes and report any regressions.
- Verify clean D3D12 validation across resize and repeated toggles.
  Use the measured net cost to decide whether to enable the prototype.
