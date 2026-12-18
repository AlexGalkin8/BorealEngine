# 051 — Compare Neural Radiance Cache with SHaRC

Status: planned. Depends on the validated
[SHaRC baseline](049-sharc-radiance-cache.md) in DeferredRenderer.

## Plan

1. Pin the NVIDIA RTXGI SDK revision and verify NRC requirements, license,
   driver and RTX hardware support. Run its supported sample on the test GPU.
2. Integrate NRC training and query stages into the multi-bounce tracing path
   used for SHaRC. Define resource ownership, synchronization, training
   budget and history reset rules.
3. Compare no cache, SHaRC and NRC on the same path tracer, with matched
   scene, camera, lighting, exposure, resolution, path budgets and denoising
   policy. Sweep cache or training budgets to compare at similar quality.
4. Use Cornell Box and Intel Sponza to test convergence, moving geometry,
   lighting changes, camera cuts and level transitions.

## Acceptance criteria

- Compare diffuse multi-bounce results against a converged reference.
  Record bias, temporal lag, light leakage and spatial detail.
- Record median and p95 GPU time for training or cache updates, resolve
  where applicable, tracing and queries, denoising and the whole frame.
  Report ray counts, convergence time and peak VRAM.
- Verify initialization, reset, resize and fallback on unsupported hardware.
  Record the measured tradeoff between NRC and SHaRC before adopting NRC.

[NVIDIA NRC paper](https://research.nvidia.com/labs/rtr/publication/muller2021nrc/)
· [RTXGI SDK](https://github.com/NVIDIA-RTX/RTXGI)
