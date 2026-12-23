# 042 — D3D12 Work Lists for G-buffer and shadow batching

Date: 2026-12-14
Status: planned, conditional on SDK and driver availability
Related roadmap: [Technology roadmap](../TechnologyRoadmap.md#adoption-order)
Authorization: planning requested by the user

## Outcome and scope

Evaluate an optional D3D12 Tier 1 Work Lists path for indexed geometry in
G-buffer, cascaded directional shadows, and depth-only point-light shadows.
The goal is to reduce CPU submission across compatible PSO variants at the
same image quality. CPU and GPU gains require measurement. Keep
`ExecuteIndirect` as the baseline, A/B control, and supported fallback.

GPU mesh culling, LOD selection, instance sorting and bindless materials
already feed [G-buffer batching](011-gbuffer-pass.md#indirect-batching).
[Shadow batching](041-shadow-draw-batching.md) shares geometry commands across
views, and CSM compacts its caster commands on the GPU. Work Lists add a GPU
program index per record so a list can submit compatible draws using several
PSO variants. Tier 2 continuations, layered shadow targets, and reflective
shadow map capture are separate follow-up candidates.

## Plan

1. **Record the baseline.** Capture matched static and moving cameras in
   `test_pbr_material`, `intel_sponza`, `village_street`, and `many_lights`.
   Record actual PSO ranges, API submissions, nonempty draws, and CPU and GPU
   time for command generation and rendering. Prioritize the first prototype
   by measured submission cost. Start with G-buffer in `intel_sponza`.
2. **Validate the platform and add the render device path.** Check the released headers,
   runtime, driver, adapter capability and debugging tools when a usable SDK
   becomes available. Add Tier 1 capability reporting, program state objects,
   program and work list signatures, program tables, and `DispatchList`
   recording. Validate two indexed draws that select different programs with
   a shared global root signature and one framebuffer setup. Track buffers,
   descriptor tables and programs through GPU completion. Exercise the
   fallback on an adapter or build without Work Lists support.
3. **Prototype G-buffer.** Reuse the existing culling output, geometry views,
   material records and instanced draw arguments. Add GPU emission of the
   list header and inline records carrying the program index and draw data.
   Compact empty entries in stable order so equal-depth draws retain their
   existing order. Map the current sidedness and winding variants to programs
   and use the existing texture table. Exercise depth prepass and depth-write
   modes and verify masked coverage. Order the record writes before graphics
   consumption, including across command lists.
4. **Extend to shadows.** Emit one list per CSM cascade and one per depth-only
   cubemap face using the existing shadow view loop. Reuse caster filtering,
   shadow LODs and opaque and masked variants. Keep the atlas viewport and
   scissor, cube-face DSV, and view projection at each view boundary. Test
   off-camera casters, empty cascades, and cube-face seams. Measure both the
   list generation and the draw work before considering layered rendering.
5. **Decide per pass.** Compare the prototype with `ExecuteIndirect` using
   identical settings, scene data, camera routes, and hardware. Select the
   default per pass after confirming coverage and measuring performance on
   supported hardware. Record the capability matrix and remaining limits.

## Acceptance criteria

- The two-program smoke test renders the expected draws. Empty lists, frame
  resource reuse, resize, and scene transitions pass the D3D12 debug-layer
  checks. Debug, Release and Deploy build and the `ExecuteIndirect` fallback
  renders with the normal pass settings on an unsupported configuration.
- Depth and all G-buffer attachments are compared with the existing path.
  Coverage agrees along the camera route that previously dropped instances
  in `many_lights`. Check both depth modes, masked materials, mirrored and
  double-sided geometry, and equal-depth ordering. Investigate any image
  difference before moving to CSM.
- Compare the full CSM atlas and all six cubemap faces against the existing
  path at matching camera and light poses. Check the rendered shadows as
  well as depth, including occluders outside the camera frustum.
- Report median and P95 CPU submission and GPU timings for command generation,
  each target pass, and the full frame. Include the API call count, executed
  draw count, and GPU memory for records and tables. Compare at 1080p in
  Release on the same adapter and driver and record RTX 3060 compatibility
  when it can be tested. A drop in API calls alone is insufficient for rollout.

## Dependency and verification status

Microsoft's public specification describes Tier 1, GPU-resident list counts
and records, and Tier 2 continuations. As of 2026-12-14, Microsoft describes
implementations as unavailable and a 2027 preview as tentative. The first
implementation step depends on a compatible SDK and driver. Verify the
published API and capability requirements again at that point.
[Microsoft Work Lists specification](https://microsoft.github.io/DirectX-Specs/d3d/WorkLists.html#work-lists-overview)

Planning source inspection completed on the working tree based on `7b5506f`.
Work Lists build, runtime, and performance checks are pending. The next step
before SDK availability is to record the `ExecuteIndirect` baseline.
