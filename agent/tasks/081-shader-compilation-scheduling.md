# 081 — Background shader compilation, Hot Reload and PSO precaching

Status: planned. Priority: P2. Depends on [079](079-shader-bytecode-cache.md)
and [080](080-pso-cache.md). Use the measured bottlenecks to choose the first slice.

## Starting point

[D3D12 Pipeline State Manager](../../engine/source/render/source/interface/d3d12/d3d12pipelinestatemanager.cpp)
polls shader and include timestamps in development builds, compiles affected
pipelines and waits for GPU idle before replacing native states. It preserves
the previous pipelines on failure. Effects and variants can create further
PSOs on demand.

## Plan

1. Profile cold and warm startup, scene changes, the first use of optional
   rendering modes and edits to a heavily shared include. Separate file
   loading, DXC, PSO creation and GPU waits.
2. Introduce a bounded worker queue when compile latency is material. Coalesce
   identical artifact and PSO requests, prioritize startup-critical work,
   and check DXC context and cache thread safety. Preserve diagnostics and
   provide progress through the [Output Log](062-editor-diagnostics.md).
3. Compile only affected variants, create candidate PSOs and publish compatible
   replacements on the render owner at a safe frame boundary. Preserve the
   active set on failure, including shaders sharing changed contracts. Reject
   stale results when a newer edit arrives. Retire old native objects using
   completion of their actual queue usage. Measure before removing the
   current GPU-idle synchronization.
4. Record requested/used PSO descriptors and warm up a bounded set of likely
   pipelines at startup or during the relevant level loading step. Compare
   recorded lists and explicit required variants. Use a correct fallback
   or loading state for a new unavailable variant. Report missed prewarming
   requests and avoid uncontrolled growth of resident PSOs.

## Acceptance criteria

- Edit several shader files during camera movement, including a syntax error
  and a shared include. Verify the prior valid image, successful recovery
  and rejection of obsolete jobs. Check repeated reload and shutdown with
  D3D12 validation enabled.
- Measure time to first playable/viewable frame, shader-ready latency,
  worst-frame and p95 time during edits and first effect toggles. Compare
  cache only, prewarm and background scheduling at matched settings.
- Check cold and warm launches, scene switches, cancellation or shutdown
  during queued work, and bounded CPU and GPU memory.

Reference: [Unreal Engine PSO precaching](https://dev.epicgames.com/documentation/unreal-engine/pso-precaching-for-unreal-engine).
