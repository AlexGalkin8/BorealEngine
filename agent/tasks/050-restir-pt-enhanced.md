# 050 — Evaluate ReSTIR PT Enhanced

Status: planned. Depends on the validated
[ReSTIR GI baseline](040-cornell-gi-comparison.md#restir-gi-plan).

## Plan

1. Study the paper and the corresponding RTXDI implementation. Pin the SDK
   revision and identify which proposed enhancements are available as code.
2. Establish a DXR multi-bounce path-tracing baseline with diffuse and glossy
   paths, explicit sampling PDFs, visibility checks and an existing denoiser.
   Keep the same scene, lighting and material definitions as ReSTIR GI.
3. Prototype ReSTIR PT, then evaluate the Enhanced techniques incrementally.
   Compare reconnection, temporal and spatial reuse, and decorrelation where
   supported by the selected implementation.
4. On Cornell Box and Intel Sponza at 1920×1080, compare the baseline path
   tracer, ReSTIR GI, ReSTIR PT and Enhanced configuration against a
   converged reference. Include moving lights, glossy reflections,
   disocclusion and camera cuts.

## Acceptance criteria

- Report image error, temporal artifacts, convergence and ray counts with
  controlled bounce and sample budgets.
- Record median and p95 GPU time for tracing, resampling, shading, denoising
  and the full frame, plus peak reservoir and scratch memory.
- Verify resize and history invalidation with D3D12 validation. Record
  feature availability, limitations and the measured adoption tradeoff.

[ReSTIR PT Enhanced paper](https://research.nvidia.com/labs/rtr/publication/lin2026restirptenhanced/)
· [RTXDI ReSTIR PT integration](https://github.com/NVIDIA-RTX/RTXDI/blob/main/Doc/RestirPT.md)
