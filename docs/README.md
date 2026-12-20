# BorealEngine documentation

[Project overview](../README.md) · [Current state and verification](current-state.md) · [Source tree](../README.md#repository-structure)

## Build and run

| Goal | Guide |
|---|---|
| Set up a Windows workstation | [Build requirements, dependencies and solutions](build.md) |
| Explore an existing scene | [Run BorealShowcase](running-showcase.md) and check the [controls](running-showcase.md#controls) |
| Compare lighting techniques | [Sponza, Cornell Box, software GI and Many Lights](../samples/borealshowcase/README.md) |
| Deform terrain and restore checkpoints | [BorealTerrain](../samples/borealterrain/README.md) |
| Create a game and edit levels | [Editor workflow](editor.md) |
| Ship selected levels | [Editor packaging](editor.md#package) or [Deploy with MSBuild](build.md#build-a-deploy-package) |

## Work with scenes

- [Projects, settings and scenes](scenes.md) explains how the engine finds
  levels, resolves model paths and reads scene data.
- [Runtime level transitions](level-transitions.md) covers scene changes,
  resets, loading status, worker jobs and GPU upload completion.
- [Command-line reference](command-line.md) lists settings overrides,
  development options and parsing rules.

## Understand and inspect a frame

1. [Follow a frame](rendering.md) from the game or editor to the screen.
   Check the [G-buffer channels](rendering.md#g-buffer-contract),
   [lighting](rendering.md#lighting-and-visibility) and
   [GI and reflection paths](rendering.md#indirect-diffuse-and-reflections).
2. [Inspect passes and debug views](tools.md#frame-inspection), use
   [Profile Stats](tools.md#profile-stats), [Tracy](tools.md#tracy) or
   [shader hot reload](tools.md#shader-hot-reload).
3. [Capture a frame with PIX or RenderDoc](gpu-capture-tools.md).
4. [Trace GPU resources and descriptors](gpu-resources.md) through creation,
   upload, submission, resize and shutdown. Run the
   [render checks](../engine/tests/render/README.md) when changing these paths.

## Project records

The [module map](../README.md#architecture) links to public headers.
[Architectural decisions](../agent/decisions/README.md) record design intent.
The [roadmap](../agent/Roadmap.md) and [task index](../agent/tasks/README.md)
track plans and past checks. For screenshots, see the [image credits](images/README.md)
and [repository presentation notes](repository-presentation.md).

## Doxygen

A generated API reference is planned. The repository currently provides
these Markdown guides and [public headers](../engine/include/engine/).
There is no project Doxygen configuration or HTML generation step.
Keep usage examples here and document ownership, lifetime and synchronization
contracts alongside the public declarations when adding API comments.
