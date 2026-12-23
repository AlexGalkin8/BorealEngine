# 080 — Pipeline state keys and D3D12 PSO caching evaluation

Status: planned. Priority: P1. Depends on [078](078-shader-permutations.md)
and [079](079-shader-bytecode-cache.md).

## Starting point

[IPipelineStateManager](../../engine/source/render/source/pipelinestatemanager.cpp)
already caches graphics and compute PSO objects by descriptor-derived strings.
The [D3D12 pipeline implementation](../../engine/source/render/source/interface/d3d12/d3d12pipelinestate.cpp)
creates native graphics and compute PSOs with the regular creation calls.
It supports replacement during Hot Reload. Persistent native cache data
and a canonical key covering actual compiled artifacts remain open.

## Plan

1. Audit and test the existing in-memory keys before using them for disk
   caching. For example, the graphics key should distinguish independent
   blend state, which the D3D12 descriptor consumes. Canonically encode
   complete effective state, root-signature layout, actual shader bytecode
   hashes, input layout, formats, sample count, render-target blend, raster,
   depth/stencil and other supported pipeline flags. Keep command signatures
   compatible with the associated root signature and indirect layout.
2. Preserve stable engine pipeline handles when Hot Reload replaces a native
   pipeline. Keep logical pipeline identity separate from the version-specific
   native PSO key so a changed shader cannot select an old native PSO.
3. Instrument PSO and root-signature creation separately from DXC, including
   in-process hits, native creation calls and first-use latency. Complete
   these initial steps before [086 — PSO Recorder](086-pso-recorder.md).
4. First measure driver-managed caching with normal D3D12 creation and with
   086's loading-time replay. Then prototype explicit native storage with
   `GetCachedBlob` / `CachedPSO` or `ID3D12PipelineLibrary`. Query shader-cache
   capabilities and compare both approaches where supported.

   | Creation policy | Driver cache only | Driver plus engine disk cache |
   |---|---|---|
   | On demand | Normal creation at first request | Load compatible native data at first request |
   | Precache | Replay the selected list at startup/level loading | Replay the same list using compatible native data |

   Keep shaders, settings, requests and in-process reuse identical. Compare
   repeated cold and warm launches, including a cold engine cache with a
   warm driver cache. Use isolated driver-cache conditions where possible;
   record uncontrolled conditions when isolation is unavailable.
5. Retain an explicit disk cache only if it improves measured loading or
   first-use latency beyond variation compared with driver precaching at
   comparable coverage. Partition it by compatible adapter, driver/runtime,
   schema and actual pipeline inputs. Validate stored data, recover from
   unsupported, corrupt and incompatible data with normal PSO creation, and
   atomically save entries. Preserve in-memory ownership.
6. Record the decision and costs. Apply the chosen policy in [081](081-shader-compilation-scheduling.md).
   Future mesh-shader and DXR state objects remain separate extensions.

## Acceptance criteria

- Distinct PSO states create distinct native cache keys. Cover graphics
  render target formats, independent blend, depth, raster, root layouts
  and compute bytecode. Equivalent descriptions reuse the in-memory PSO.
- Report all four modes for repeated startups and first-use sequences with
  optional effect toggles. Record DXC work separately, time to first viewable
  and playable frame, native creation duration and counts, precache hits,
  misses and late requests, median/p95/p99 and worst frame times, frames above
  16.67 ms, peak and resident CPU/GPU memory, disk size and I/O. Record driver
  and engine cache conditions separately and compare output at matched settings.
- Document whether driver caching plus precaching is sufficient. If retaining
  native engine storage, verify invalidated, incompatible and malformed blobs
  fall back correctly and preserve rendering output.
- A shader Hot Reload changes the affected native key and replaces the
  active state without invalidating unrelated engine handles. Confirm
  resource and command-signature compatibility with D3D12 validation.

## References

- [D3D12 cached pipeline state](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_cached_pipeline_state)
- [D3D12 Pipeline Library](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device1-createpipelinelibrary)
- [Unreal Engine PSO precaching](https://dev.epicgames.com/documentation/unreal-engine/pso-precaching-for-unreal-engine) and [shader stutter discussion](https://www.unrealengine.com/tech-blog/game-engines-and-shader-stuttering-unreal-engines-solution-to-the-problem).
- [Wicked Engine graphics in 2024](https://wickedengine.net/category/devblog/2024/12/10/wicked-engines-graphics-in-2024/index.html) for PSO warm-up and driver caching.
- [Godot pipeline compilation](https://docs.godotengine.org/en/stable/tutorials/performance/pipeline_compilations.html) and [D3D12 backend](https://github.com/godotengine/godot/blob/master/drivers/d3d12/rendering_device_driver_d3d12.cpp).
