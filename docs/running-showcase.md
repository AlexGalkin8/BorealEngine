# Run BorealShowcase

## Launch from the checkout

1. Follow the [build guide](build.md) and fetch the [Intel Sponza assets](../samples/borealshowcase/README.md#intel-sponza)
   with Git LFS. Debug and Release start in `intel_sponza`.
2. Open [BorealShowcase.slnx](../samples/borealshowcase/BorealShowcase.slnx),
   choose **Debug | x64** or **Release | x64**, and set **BorealShowcase** as
   the startup project. Build the solution and press **F5**.
3. Press **F6** to open **Levels**. Click a level or select one with the arrow
   keys and press **Enter**. During a switch the loading panel shows the target
   level. Press **F6** again to close the menu without switching.

To launch a Release build directly, run these commands from the repository root.

```powershell
Set-Location .\samples\borealshowcase
.\build\bin\x64\Release\BorealShowcase.exe
```

Visual Studio sets the working directory to the sample project. Debug and
Release resolve the default [settings](../samples/borealshowcase/data/settings.json)
and its relative data root from that directory. The build also copies settings,
input and selected levels to the output, but that copy contains only a subset
of the project. The loading UI always loads from `data/ui` beside the executable.
The shader compiler looks for a staged `shaders` directory there first, then
searches parent directories for `engine/shaders`.

The default Deploy package starts in `motion_vectors` and includes
`test_pbr_material` as the second level. Its settings and data resolve relative
to the executable. See [Build a Deploy package](build.md#build-a-deploy-package).

## Choose a level

| Level | What to inspect |
|---|---|
| `intel_sponza` | Directional lighting, the sky and indirect light in the atrium |
| `cornell_box` and `cornell_box_spheres` | Diffuse color bleeding, shadow filtering and reflections |
| `many_lights` | Tiled light culling and the point-shadow cubemap budget |
| `test_pbr_material` and `pbr_materials_test` | glTF materials and the metallic sphere grid |
| `motion_vectors` | Motion vectors and temporal history |

For controlled comparisons, see the [Showcase experiments](../samples/borealshowcase/README.md).
For level discovery and asset paths, see [Scenes](scenes.md).

## Tools

In Debug or Release, press **F1** and choose **Render > Render Graph** to inspect
pass status and resources. Use **Render > Passes** to open individual pass
controls, **Render > Debug view** to inspect intermediate results, and
**Scene > Restart Level** to reload the current level.

For descriptor heaps and engine counters, open **Engine > Profile Stats**,
select **Advanced**, then choose **Counters**. See [Profile Stats](tools.md#profile-stats)
and the [GPU capture guide](gpu-capture-tools.md).

## Controls

| Action | Default input |
|---|---|
| Move forward / backward | W / S |
| Move left / right | A / D |
| Move up / down | E / Q |
| Move faster | Hold Left Shift |
| Look around | Hold the right mouse button and move the mouse |
| Toggle the level menu | F6 |
| Select a level in the menu | Up / Down, then Enter, or click a level |
| Toggle the debug menu in Debug or Release | F1 |
| Toggle borderless fullscreen | F11 |

The **Levels** menu captures game input while open. Edit movement bindings,
speed, sprint multiplier and mouse sensitivity in [input.json](../samples/borealshowcase/data/input.json).
The Windows input code checks the right mouse button directly for mouse look.
