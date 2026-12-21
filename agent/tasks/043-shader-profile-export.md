# 043 — Export shader variants and profiling metrics

Date: 2026-12-14
Status: planned
Related roadmap: [Technology roadmap](../TechnologyRoadmap.md#adoption-order)
Authorization: planning requested by the user

## Outcome

Export a versioned JSON report for a selected shader variant, with DXIL and a
readable disassembly. Make the compiler report available immediately after
compilation. Make GPU-specific data attachable to the same variant when a
supported backend or capture provides it. Use the report to compare shader
changes before and after a performance experiment.

## Metric sources

| Source | Fields to collect |
|---|---|
| DXC output and reflection | Shader path, stage, entry point, profile, defines, DXC version, arguments, shader hash, bytecode and disassembly. Resource bindings, compute thread-group dimensions, and static counts for instructions, texture operations, flow control and barriers when reported. |
| Static DXIL analysis | Peak live scalar values and their locations in the disassembly. Label counts as intermediate representation metrics and identify the analysis version. |
| GPU backend compiler or static analyzer | On a named target and driver, record allocated registers per thread, shared memory, spill or stack allocation, theoretical occupancy, and the limiting resource when exposed. Store architecture-specific latency estimates with their model and units if a supported tool provides them. |
| PIX or Nsight Graphics capture | When available for the selected scope, attach GPU timing, achieved occupancy, stall reasons, local-memory traffic, cache hit rates and memory traffic. Preserve the counter name, unit, normalization, and whether it describes a shader stage, draw, dispatch or pass. Label live timing and capture replay separately. |

Keep theoretical occupancy, achieved occupancy, static latency estimates,
measured timing and sampled stalls in separate fields. The DXIL liveness count
does not determine the physical register allocation. Missing or unsupported
metrics have an explicit unavailable status and reason.

## Plan

Share variant IDs, compiler inputs and cached artifact metadata with
[078](078-shader-permutations.md) and [079](079-shader-bytecode-cache.md).
RSM Gather is the historical comparison fixture. Select an available GI or
light-culling compute variant in the current tree if that shader is no longer
present, and retain the archived RSM comparison where available.

1. **Export DXC artifacts first.** Add an opt-in development export at the
   shader compiler and pipeline state manager. Save reflection, disassembly,
   the compiled shader, the actual compile settings and the shader hash. Tie
   each artifact to its PSO key and stage. Include hardware and driver details
   only on GPU-specific records. Deduplicate repeated compiles and verify that
   hot reload associates the new hash with the replacement shader. Keep shader
   export in developer configurations and use the existing Deploy exclusions.
2. **Compare static metrics.** Start with two available variants of a GI
   shader, then add a compute example such as tiled light culling. Use a
   corresponding DXIL liveness comparison to validate the reported peak and
   the mapping to disassembly. Export a small CSV summary alongside JSON if
   it helps compare variants across revisions.
3. **Attach GPU-specific data.** Validate an import path from an available
   vendor compiler or profiler artifact. Begin with the RTX test adapter
   through Nsight Graphics or PIX as available. Match bytecode hash and stage,
   plus PSO or captured event identity when the bytecode is shared across
   pipelines. Record adapter, driver, tool version, event or capture ID,
   scene, resolution and render settings. Verify available exports before
   choosing an automatic importer or a manual import step.

## Acceptance criteria

- In Debug and Release, a selected shader produces a readable report and the
  matching DXIL artifacts on demand. The two selected variants and their builds
  after hot reload are distinguishable by the recorded settings and hash.
  A compute shader reports its reflected thread-group size. Deploy has no
  shader export entry point.
- A comparison with the selected shader's disassembly analysis matches the
  reported static counts and peak liveness for the same compiled artifact.
  A capture example links the shader variant to the intended draw or dispatch
  and shows clearly which metrics came from the hardware and which were
  estimated. Unsupported metrics remain identifiable in the report.
- One baseline and one changed shader can be compared side by side with
  matching settings. Static changes can be reviewed from the compiler report.
  Any claim about execution time uses a separate live timing comparison.

## References

- [DXC compiler outputs](https://github.com/microsoft/DirectXShaderCompiler/blob/main/include/dxc/dxcapi.h)
- [D3D12 shader reflection fields](https://learn.microsoft.com/en-us/windows/win32/api/d3d12shader/ns-d3d12shader-d3d12_shader_desc)
- [AMD Radeon GPU Analyzer](https://gpuopen.com/rga/)
- [NVIDIA Nsight Graphics Shader Profiler](https://docs.nvidia.com/nsight-graphics/UserGuide/shader-profiler.html)
- [Boreal GPU capture workflow](../../docs/gpu-capture-tools.md)
