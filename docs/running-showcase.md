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
Release resolve the default [settings](../samples/borealshowcase/config/settings.json)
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
| `cornell_box_spheres` | Diffuse color bleeding, shadow filtering and reflections |
| `directional_shadows` | Cascade coverage and directional shadow filtering |
| `village_street` | Outdoor lighting, shadows and moving the camera between buildings |
| `many_lights` | Tiled light culling and the point-shadow cubemap budget |
| `test_pbr_material` | glTF materials |
| `motion_vectors` | Motion vectors and temporal history |

For controlled comparisons, see the [Showcase experiments](../samples/borealshowcase/README.md).
For level discovery and asset paths, see [Scenes](scenes.md).

## Tools

In Debug or Release, press **F1** and choose **Render > Render Graph** to inspect
pass status and resources. Use **Render > Passes** to open individual pass
controls, **Render > Render Targets** to inspect intermediate results, and
**Scene > Restart Level** to reload the current level.

Toggle **Render > Render Targets** in the debug menu to open or close the live render
target strip. Scroll through the thumbnails and click one for a full-size
preview. Each thumbnail and the active preview show the source texture debug name in parentheses for lookup in RenderDoc.
Use **Views** for diagnostic modes such as isolated lighting contributions.
Enable **Pixel Inspector** and hover over the image to see zero-based source
coordinates and the sampled values. Texture previews report shader-readable
values before preview mapping. Depth is device depth. Final and diagnostic
views without a selected texture report normalized display RGBA before UI.
The tooltip waits for a matching GPU sample and ignores letterbox bars.
**F4** returns to Final while keeping the strip open. Closing the strip also
restores Final. F2 and F3 cycle diagnostic modes even with the menu hidden.

Open **Render > Denoisers** or expand **Denoiser settings** in the pass
settings (Advanced where available). Software GI uses the method selected
in the GI pass. REBLUR and RELAX retain separate profiles. Software Specular
uses REBLUR. Diffuse Sky and XeGTAO expose RELAX when selected in Deferred
Lighting and Ambient Occlusion respectively.

**Reset filter** restores only the current profile. NRD restarts its history
when a tuning value changes. Let the image converge before comparing results.
Use **Max history** and **Fast history** for temporal response, **Firefly
scale** for sparse bright REBLUR samples, and the spatial controls for blur
and edge retention. Moving-light caps only shorten the regular accumulation
limits. The bilateral fallback counts samples instead of frames.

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
| Previous / next debug view in Debug or Release | F2 / F3 |
| Return to Final in Debug or Release | F4 |
| Toggle borderless fullscreen | F11 |

The **Levels** menu captures game input while open. Edit movement bindings,
speed, sprint multiplier and mouse sensitivity in [input.json](../samples/borealshowcase/config/input.json).
The Windows input code checks the right mouse button directly for mouse look.
