# BorealEngine documentation

## Current capabilities

- [Current state](current-state.md): implemented scope, source revisions and verification limits.
- [Editor workflow](editor.md): projects, level authoring, Play and packaging.
- [Runtime level transitions](level-transitions.md): game API, worker preparation and GPU upload completion.

## Run and inspect the sample

- [Build BorealEngine](../README.md#build) covers prerequisites, submodules,
  and the Visual Studio solution.
- [Run BorealShowcase](running-showcase.md) covers launch setup and
  scene selection. See [Controls](running-showcase.md#controls) for input bindings.
- [Tools](tools.md) is the entry point for the
  [command-line reference](command-line.md) and
  [GPU capture guide](gpu-capture-tools.md).

## Develop the engine

- [Engine modules](../README.md#architecture) and the
  [repository layout](../README.md#repository-structure) show where to start
  in the source tree.
- The [deferred pipeline decision](../agent/decisions/001-deferred-pipeline.md)
  and the [resource ownership decision](../agent/decisions/003-resource-ownership.md)
  record the rationale behind the design.
- The [GPU resource manager smoke check](../engine/tests/render/README.md)
  describes how to exercise creation, upload, and teardown.

## Next pages

1. **Running the sample and working with scenes.** Link to the build and CLI
   instructions. Explain the working directory, scene selection, scene JSON,
   and how model paths resolve.
2. **Rendering architecture.** Follow a frame from the engine loop through
   the deferred passes to presentation. Show where the scene, renderer,
   and D3D12 backend exchange data.
3. **G-buffer and deferred PBR.** Document render-target formats and channel
   meanings, glTF metallic-roughness inputs, lighting, and debug views.
4. **GPU resources and descriptors.** Explain ownership, upload, resize,
   shutdown, and when each queue's fence permits descriptor reuse.

## Doxygen

Use this index and the guides in this directory as the Markdown sources for
the HTML manual. Generate the C++ API reference from documentation comments
in `engine/include/engine`. Keep usage and architecture in the guides, and
document caller-facing contracts alongside public declarations. For render
interfaces, spell out ownership, lifetime, and synchronization requirements
where they affect callers.
