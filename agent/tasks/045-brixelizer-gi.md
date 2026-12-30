# 045 — Prototype FidelityFX Brixelizer GI

Status: deferred experiment outside the first stable release. Use the software GI baseline in
[task 040](040-cornell-gi-comparison.md#software-gi-milestone).

## Scope

Prototype diffuse indirect lighting through Brixelizer sparse distance fields
in the DX12 renderer. Keep the existing GI paths selectable for comparisons.
Specular GI is a follow-up candidate.

## Plan

1. Build and run the official DX12 sample. Record SDK revision, dependency
   license, adapter, driver and required capabilities. Test on the RTX 3060
   when available and record any gaps in hardware coverage.
2. Capture comparable baselines for Hybrid SSGI/RSM and Radeon Rays Software GI
   from task 040. Include BVH construction and probe updates where applicable.
3. Register Cornell Box geometry with Brixelizer, build and update the SDF,
   and composite the diffuse result through the existing GI path. Keep the
   specular path fixed. Add raw diffuse and SDF debug views.
4. Compare fixed-camera results and motion at 1920×1080 using the same scene,
   lighting and exposure. Exercise off-screen color bounce, a thin partition,
   a moving object, a camera cut and resize.

## Acceptance criteria

- Record startup and D3D12 validation results, including fallback when the
  Brixelizer path is unavailable.
- Report median and p95 GPU times for SDF build/update, GI and total frame,
  plus peak VRAM. Report first-use and steady-state costs separately.
- Compare against both existing GI paths and the Cornell Box reference.
  Record light leaks, temporal stability and response to scene changes.
  Use those results to decide whether to retain the prototype as an engine path.

[AMD technique documentation](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/brixelizer-gi/)
