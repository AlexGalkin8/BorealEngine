# 046 — Prototype Hi-Z occlusion culling

Status: first current-frame prototype implemented and enabled by default. Depends on the reference depth-pyramid work in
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

## Prototype evidence

The GPU mesh culling pass can re-test opaque world AABBs after the depth
prepass against a separate max-depth hierarchy. The second visibility list
feeds G-buffer drawing. Near-plane intersections and partially off-screen
bounds remain visible. Translucency retains the frustum-only path. The Debug
Menu exposes the switch and the number of additionally rejected instances.

Release, RTX 3070 Ti Laptop GPU, 1920 by 1080, 20 measured static frames per
case after 16 warm-up frames. Geometry cost includes both culling submissions,
depth hierarchies for occlusion, depth prepass and G-buffer.

| Scene | Visible before / after | Geometry median off / on | P95 off / on |
| --- | ---: | ---: | ---: |
| Intel Sponza | 252 / 220 | 0.851 / 0.975 ms | 0.867 / 0.994 ms |
| Village Street | 101 / 96 | 0.678 / 0.774 ms | 0.693 / 0.781 ms |

The displayed albedo matched exactly at the fixed camera positions and at
four sampled positions of each 24-frame Cornell Box and Village camera pass.
The measured scenes did not benefit from the extra GPU work. The user chose
to enable the option by default for further testing. Moving occluders, camera
cuts and a larger occlusion-heavy workload remain follow-up validation cases.
