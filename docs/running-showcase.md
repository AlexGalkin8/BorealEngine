# Run BorealShowcase

1. Open the sample solution and set **BorealShowcase** as the startup project.
2. The debugger uses `$(ProjectDir)` (the `samples/borealshowcase` directory) as its working directory.
3. Build the sample. The build copies the x64 DXC runtime from the selected Windows SDK and
   `WinPixEventRuntime.dll` from the restored NuGet package, plus the Assimp runtime
   in the default configuration, into the executable's output directory.
   Shader compilation happens at runtime.
4. Launch the sample with the selected configuration. Development builds locate the
   engine shader directory from the sample executable's location in the checkout.

The executable is built under `samples/borealshowcase/build/bin/x64/<Configuration>/`. Launching it directly still requires `samples/borealshowcase` as the working directory.

The sample reads `data/settings.json` and starts in `test_pbr_material`, a
glTF material test scene, with PBR lighting enabled by default. Press **F1 → Scene** to switch to `pbr_materials_test`
for the metallic sphere grid or `pudge_lighting` for a textured character
under directional and point lights. Scene definitions live in
`data/scenes/<scene>/<scene>.json` and resolve model paths from the scene's
`models` directory when `scene_path` names that scene.

## Tools

See the [tools guide](tools.md) for command-line commands and GPU capture.

In Debug and Release builds, open **F1 → Render → Rendering statistics → Counters**.
The **RHI** group shows draw calls, submitted triangles and compute dispatches
from the last frame submitted by the engine, plus the running total of failed
shader-visible descriptor allocations. The draw totals include render passes and
overlays. Triangle counts include instances of triangle-list draws.

Engine code can register named counters by group with `core::DebugStats::registerStat`
and keep the returned handle for `add` and `set`. Frame counters publish and
reset at the end of the engine frame. Persistent counters keep their values
across frames. Deploy builds omit this instrumentation.

In Debug and Release builds, open **F1 → Render → Rendering statistics → Descriptor heaps**
to see capacity, current use, free slots and peak use since heap creation.
The shader-visible heap also shows the largest contiguous free range. Its used
count includes descriptors waiting for GPU completion and reclamation.

## Controls

| Action | Default input |
|---|---|
| Move forward / backward | W / S |
| Move left / right | A / D |
| Move up / down | E / Q |
| Move faster | Hold Left Shift |
| Look around | Hold right mouse button and move the mouse |
| Toggle the debug menu and panels | F1 |
| Toggle borderless fullscreen | F11 |

Movement bindings, speed, sprint multiplier, and mouse sensitivity are configured in `samples/borealshowcase/data/input.json`. Mouse look is currently gated directly by the right mouse button in the Windows input implementation.
