# 048 — Integrate an experimental Capsaicin renderer

Status: planned. Depends on a reproducible comparison baseline from
[task 040](040-cornell-gi-comparison.md).

## Scope

Add an optional `CapsaicinRenderer` implementation of `IRenderer` for
comparing AMD GI-1.2 with BorealEngine's deferred renderer. Start from the
upstream Capsaicin executable and validate the integration boundary before
porting or wrapping its rendering code.

## Stages

1. **Upstream baseline.** Pin and build Capsaicin with its GFX dependency
   according to the upstream CMake instructions. Record licenses, SDK and
   driver versions, and check DXR support on the target RTX. Verify GI-1.2
   and the reference path tracer on an upstream sample.
2. **Shared comparison scenes.** Adapt Cornell Box and Intel Sponza to
   Capsaicin's scene input. Match geometry, transforms, material parameters,
   camera path, lighting, exposure, render resolution and warm-up. Record
   unavoidable differences in HDR output, BRDF and tone mapping.
   Compare diffuse and specular indirect lighting separately with the
   existing Boreal GI modes and Capsaicin's reference path tracer.
3. **Integration feasibility.** Inspect GFX device, queue, descriptor,
   resource creation and submission ownership. Decide how Capsaicin can
   use the existing D3D12 device and queue and write its result into an
   engine-managed output texture. Define explicit external resource states,
   fence ownership and scene conversion. Keep the resource manager's
   ownership contract. If an adapter requires a larger architecture change,
   document the tradeoff and retain the external comparison runner.
4. **Optional renderer.** Add a renderer technique selected at startup and
   a factory specialization for `CapsaicinRenderer`. Implement the normal
   render, resize, scene preparation and history invalidation contracts.
   Audit the Deferred-specific settings, pass diagnostics and viewport
   picking methods currently exposed by `IRenderer`. Expose renderer
   capabilities so unsupported controls have clear behavior. Start with
   Showcase and extend to the editor viewport after the runtime path works.
5. **Comparison and decision.** Run both renderers with the shared
   comparison scenarios. Test motion, moving lights and geometry, camera
   cuts, resize and level changes. Record which individual GI-1.2 techniques
   warrant a later integration into the deferred renderer.

## Acceptance criteria

- The standalone comparison reports pinned revisions and same-scene
  captures at 1920×1080, including a path-traced quality reference.
- The optional renderer launches through the existing engine entry point
  on a compatible adapter and produces a valid output for the comparison
  scenes. Verify resource ownership, repeated level transitions and clean
  D3D12 validation at shutdown and resize.
- Record median and p95 full-frame and GI GPU timings, CPU frame time,
  cache update costs, peak VRAM, and visual errors in motion. Identify
  differences in tracing backends and workloads when interpreting results.
- Record unsupported hardware or editor features and the available fallback
  to DeferredRenderer. Keep Deploy packaging and dependency compatibility
  explicit before enabling the renderer outside research builds.

Upstream: [AMD Capsaicin](https://github.com/GPUOpen-LibrariesAndSDKs/Capsaicin/).
