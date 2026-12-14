# 011 — Opaque G-buffer pass

The renderer submits `DepthPrepass`, `GBufferPass`, and
`GBufferBaseColorPreview` in that order. The G-buffer pass reuses the depth
attachment with an equal comparison and writes disabled. Both color targets
return to shader-resource state after the pass. The renderer replaces the
depth and color targets together on resize.

| Attachment | Format | Contents |
|---|---|---|
| `GBufferAlbedo` | `RGBA8_UNORM_SRGB` | Base color and opaque coverage in alpha. Shader reads return linear RGB. |
| `GBufferWorldNormal` | `RGBA16_FLOAT` | Signed world-space shading normal. |

The preview reads albedo and encodes it for the existing UNORM back buffer.
The G-buffer samples glTF normal maps as linear RGBA8 using the material's
UV set and scale. It uses imported normals and tangents when present.
Without tangents, the shader reconstructs the tangent basis from
world-position and UV derivatives. Without a usable map or tangent basis,
it writes the mesh normal, falling back to the geometric normal if needed.
MikkTSpace generation, texture transforms, other material channels, and
depth sampling for deferred lighting are future work.

## Verification

- Debug and Release x64 built with a temporary debug-information override
  for the local MSPDB issue.
- The Debug sample passed the resize smoke check with and without RenderDoc.
- RenderDoc XML confirmed the three command lists in submission order,
  the two MRT formats, and the shared depth resource.
- GPU readback confirmed visible output at 1280×720 and 960×540, with no
  D3D12 errors or corruption messages under GPU-based validation.
- On the default `pudge.glb` scene, GPU readback showed 109,885 covered
  pixels in `GBufferWorldNormal` changing when normal maps were disabled.
- A copy of the same model with `TANGENT` attributes removed also changed
  the normal target with maps enabled, exercising the derivative fallback.

## Indirect batching

The GPU mesh path combines consecutive opaque and masked batches that use
the same G-buffer PSO. The command order preserves equal-depth surface
ordering. Each indirect command selects a GPU-local material record with
the visible instance offset, material factors, and texture indices. The
material texture table is shared across the G-buffer command list. Depth
Prepass and G-buffer share the compute dispatch that fills the commands
from the GPU culling counts.

The batched G-buffer uses the existing unbounded SRV table capability.
The per-batch draw path handles single batches and remains available when
the indirect pipeline or its bindings are unavailable. The pass supports
both equal-depth testing after Depth Prepass and writing its own depth.

At 1280×720, all seven G-buffer attachments matched the per-batch path
bit for bit in both depth modes in `test_pbr_material`, `village_street`,
and `intel_sponza`. Depth also matched when the G-buffer wrote it.
The D3D12 debug layer reported zero warnings and errors in all three
scenes. The PBR test also passed with GPU-based validation enabled.

| Scene | G-buffer ExecuteIndirect calls before | After |
|---|---:|---:|
| `test_pbr_material` | 47 | 7 |
| `village_street` | 124 | 1 |
| `intel_sponza` | 401 | 105 |

### Ordering GPU-generated indirect commands

In `many_lights`, a 120-frame pan and sidestep exposed missing cube instances
in the depth buffer with grouped indirect draws. Eight of the 21 sampled
camera poses differed from the per-draw CPU path. GPU readback included the
missing instances in both visibility lists and in the indirect draw records.
Disabling RSM or depth sorting did not resolve the discrepancy.

The depth and G-buffer command lists now transition the GPU-written command
buffer back to `INDIRECT_ARGUMENT` before consuming their first group.
D3D12 can preprocess a command list's indirect draws at the start of that
list in the absence of such a transition. The transition orders that work
after the culling command list that writes the arguments.
[DirectX specification](https://microsoft.github.io/DirectX-Specs/d3d/IndirectDrawing.html#implementation-details)

After the fix, the sampled depth matched the per-draw CPU path on all 21
camera poses in Release with default settings, GPU sorting disabled, and an
eight-light RSM budget. The depth and G-buffer still used grouped draws.
Captures and results are under `engine/build/checks/moving-geometry-final/`.
