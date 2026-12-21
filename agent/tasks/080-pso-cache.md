# 080 — Pipeline state keys and persistent D3D12 PSO cache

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
3. Measure CPU time for root-signature and PSO creation. Prototype persistent
   graphics and compute PSO data using D3D12 cached blobs or Pipeline Library.
   Compare both approaches where supported, query shader-cache capabilities,
   and select one persistent strategy for the first integration.
4. Partition the native cache by compatible adapter, driver/runtime, schema
   and pipeline inputs. Validate persisted data, recover from unsupported,
   corrupt and incompatible data by creating the normal PSO, and atomically
   save new entries. Preserve the existing in-memory ownership.
5. Expose PSO creation/cache metrics separately from DXC compilation. Keep
   future mesh-shader and DXR state-object support as separate extensions.

## Acceptance criteria

- Distinct PSO states create distinct native cache keys. Cover graphics
  render target formats, independent blend, depth, raster, root layouts
  and compute bytecode. Equivalent descriptions reuse the in-memory PSO.
- Compare empty and populated disk caches on two startups. Record DXC
  work, PSO creation time, native hit/miss/fallback counts and disk size.
  Record driver-cache conditions separately from the engine's cache state.
  Reject incompatible or malformed blobs and preserve rendering output.
- A shader Hot Reload changes the affected native key and replaces the
  active state without invalidating unrelated engine handles. Confirm
  resource and command-signature compatibility with D3D12 validation.

## References

- [D3D12 cached pipeline state](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_cached_pipeline_state)
- [D3D12 Pipeline Library](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device1-createpipelinelibrary)
