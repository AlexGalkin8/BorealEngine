# 074 — Material graph

Status: planned. Priority: P2. Stage: E10.

## Starting point

Build on [059](059-editor-materials.md) once ordinary material instances work
in the editor and packaged levels. Use the current [surface inputs](../../engine/shaders/mesh_material.hlsli)
and [G-buffer pass](../../engine/shaders/gbuffer.hlsl) as the first output contract.

## Steps

1. Choose a small graph that the inspector cannot conveniently express.
   Start with typed constants, UVs, texture samples, multiply, mix and a PBR
   output. Define defaults and color spaces. Validate connections and cycles.
2. Save nodes, links and exposed parameters in a versioned project asset.
   Preview on a test mesh. Map errors to the originating node through
   [062](062-editor-diagnostics.md) and keep the last valid preview on failure.
3. Define how the graph produces runtime material data or shader variants.
   Reuse the current shader build and packaging path where possible. Track
   resource bindings, compile time, variant count and unsupported passes.
   Keep the first graph opaque and limit it to validated material channels.

## Acceptance criteria

- Reproduce a reference PBR material with a texture and tint. Compare the
  output and relevant G-buffer channels against the inspector version.
- Change an exposed parameter on only one instance, undo, save and reopen.
  Reject an invalid link and a cycle without corrupting the saved asset.
- Verify a packaged level uses the authored material without the graph editor.
  Record shader variants, build time and GPU cost against the reference.
