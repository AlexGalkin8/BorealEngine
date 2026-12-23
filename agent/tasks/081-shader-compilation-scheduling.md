# 081 — Background shader compilation, Hot Reload and PSO precaching

Status: planned. Priority: P2. Depends on [079](079-shader-bytecode-cache.md),
[080](080-pso-cache.md)'s caching comparison and [086](086-pso-recorder.md)'s
initial replay. Use the measured bottlenecks to choose the first slice.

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
4. Extend 086's loading-time replay with bounded asynchronous precaching and
   prediction from scene resources and renderer settings. Prioritize critical
   pipelines, track missed and late requests, and use a correct fallback or
   loading state for a new unavailable variant. Compare with the initial replay
   and avoid uncontrolled growth of resident PSOs.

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

## References

- [Unreal Engine PSO precaching](https://dev.epicgames.com/documentation/unreal-engine/pso-precaching-for-unreal-engine).
- [Godot pipeline compilation](https://docs.godotengine.org/en/stable/tutorials/performance/pipeline_compilations.html) for precompilation, ubershaders and specialization.
- [Wicked Engine graphics in 2024](https://wickedengine.net/category/devblog/2024/12/10/wicked-engines-graphics-in-2024/index.html) for low-priority pipeline warm-up.
