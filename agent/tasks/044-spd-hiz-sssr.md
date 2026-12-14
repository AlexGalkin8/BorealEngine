# 044 — Evaluate FidelityFX SPD for reflection depth hierarchy

Status: planned. Related milestone: M3–M4 rendering follow-up.

## Scope

Evaluate SPD for the per-frame Hi-Z pyramid used by hierarchical screen-space
reflections. Keep material texture mip generation and Deploy cooking on the
existing CPU path.

## Plan

1. Capture the existing SSR baseline at 1920×1080 on a fixed scene and camera
   path. Record the hit image and GPU time for tracing and composition.
2. Build a reference GPU pyramid with one dispatch per mip. Define depth
   reduction and edge handling for the traversal contract. For the nearest
   depth, use min with standard Z and max with reversed Z.
3. Compare SPD against the reference with identical traversal settings,
   including an odd viewport size and resize. Inspect every generated mip
   against the reference and verify UAV/SRV transitions with D3D12 validation.
   If integrating the full FidelityFX SSSR effect, use its built-in SPD path
   and keep the reference reduction as a validation aid.
4. Compare current SSR and hierarchical tracing with denoising disabled.
   Evaluate the denoiser separately using the same raw reflection signal.
   Check a static view, a camera pan, a moving object and an off-screen exit.

## Acceptance criteria

- The reference pyramid produces matching mip values with legacy and Enhanced
  Barriers. Inspect per-mip dependencies in PIX and run D3D12 GPU-based
  validation across resize and consecutive frames. Record GPU timings for
  both barrier paths with the dispatch sequence held constant.

- Depth bounds agree with the reference at screen edges and after resize.
- Report pyramid, tracing and optional denoiser GPU timings separately.
  Compare pyramid plus tracing against current SSR at comparable hit quality.
  Record the revision, hardware, resolution and measurement settings.
- Record visible misses, flicker and history trails. Keep SPD as a candidate
  if the measurements do not justify adopting it.

## Enhanced Barriers prototype

Check `D3D12_FEATURE_D3D12_OPTIONS12::EnhancedBarriersSupported`. Keep the
legacy path as the baseline and fallback. Select one barrier path for the
pyramid in a run. Where the source depth resource crosses between models,
define the handoff explicitly.

Record the sync scope, access and layout for each dependency: depth prepass
write to Hi-Z input read, mip UAV write to the next dispatch's SRV read,
and final pyramid reads by the consumer. Scope texture barriers to the mips
involved. For SPD, verify the barriers around its dispatch separately from
the one-dispatch-per-mip reference.

## Research findings beyond Hi-Z

The current D3D12 texture transition helper uses legacy `ResourceBarrier` for
all subresources. Prioritize paths where tighter dependencies or subresource
ranges can be tested independently.

| Candidate | Existing dependency and experiment |
|---|---|
| GPU mesh culling and shadow draw batching | The compute pass writes indirect arguments as a UAV and `ExecuteIndirect` consumes them. Use a buffer barrier scoped from compute to indirect execution. Keep the shader-read and readback branches explicit. Compare draw counts, coverage and timings. This is the first follow-up after Hi-Z. |
| Compute SSAO and exposure | SSAO writes raw AO, filters it and passes the result to lighting. Exposure writes a histogram, resolves EV and passes it to tone mapping. Prototype one chain and scope each dependency to its actual producer and consumer. Compare identical outputs and measure each chain before expanding the migration. |
| Bloom and reflection color pyramids | When a mip-chain implementation exists, reuse the Hi-Z subresource-range pattern for UAV writes and subsequent mip reads. Preserve each effect's filter and compare identical dispatches. |
| Shared scene depth and shadow atlas | Audit sequences that restore depth-write after a reader and then transition back for the next reader. Group compatible reads only where no intervening clear, write or incompatible binding needs a different state. Compare captures with the same pass order before expanding to shared resources. |
| Hybrid reflections and denoising | Track ray batches, shading output and temporal history through compute, SDK and composite stages. Define the legacy/enhanced handoff at SDK boundaries and validate resets and resize. |

Resource synchronization, visibility and texture layout can be expressed
separately. Performance depends on the workload and driver. Use the documented
COMMON handoff when crossing barrier models for the same resource. Treat
cross-queue scheduling and transient memory aliasing as separate experiments
with their own evidence and prerequisites.

[FidelityFX SSSR](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/stochastic-screen-space-reflections/)
· [D3D12 Enhanced Barriers specification](https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html)
