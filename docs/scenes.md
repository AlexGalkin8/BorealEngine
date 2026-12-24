# Projects, settings and scenes

A project selects a settings file. The settings select a data directory and
a startup level. Each level describes the scene and refers to its assets.
Use the [editor](editor.md#author-a-level) to create and save levels or
follow the examples below to inspect the files directly.

## Try a different startup level

After a [Release build](build.md#build-the-solution), run this from the
repository root. It opens the material sphere grid for one session and
leaves the normal Sponza startup settings intact.

```powershell
Set-Location .\samples\borealshowcase
.\build\bin\x64\Release\BorealShowcase.exe --settings data/pbr_materials_test_settings.json
```

Compare the [sphere preset](../samples/borealshowcase/data/pbr_materials_test_settings.json)
with the [default settings](../samples/borealshowcase/data/settings.json).
Press **F6** to change levels at runtime. Use **Set as Startup Level** in
the editor for a persistent change.

## Find the settings and data

The editor reads a project descriptor such as
[BorealShowcase.borealproject](../samples/borealshowcase/BorealShowcase.borealproject).

```text
BorealProject 1
data/settings.json
engine_version 0.1.0-dev
```

The third line is optional. New scenes include `"format_version": 1` and
`"engine_version": "0.1.0-dev"` at the root. The editor adds these fields to
legacy scenes on explicit save. See [file compatibility](file-formats.md)
for the rules used by the editor, runtime and Deploy.

Standalone games default to `data/settings.json`. The
[`--settings` option](command-line.md) changes the settings file only.
Relative paths in Debug and Release use the process working directory.
Launch from the sample project to see its full level list. Deploy resolves
relative settings and data paths from the executable directory.

The sample organizes settings into `engine` and `renderer` arrays of objects.
The [settings reader](../engine/source/engine/source/settings.cpp) looks for
keys by name in the file text. Keep each setting unique. In development,
an unreadable file leaves the [compiled defaults](../engine/include/engine/settings.h)
in effect, including `test_pbr_material` as the startup level.

| Setting | Effect |
|---|---|
| `data_root_path` | Root for input, scenes and assets. Both samples use `data`. |
| `default_scene_name` | Level directory and JSON file stem, such as `intel_sponza`. |
| `input_config_name` | Input file stem. The value `input` selects [data/input.json](../samples/borealshowcase/data/input.json). |
| `window_name`, `window_width`, `window_height` | Title and initial window size. For standalone rendering the engine takes the actual render dimensions from the swap chain, overriding `render_width` and `render_height` at startup. |
| `ambient_occlusion`, `screen_space_reflections`, `software_specular_reflections`, `software_specular_ssr_fallback` | Showcase selects XeGTAO and enables hybrid reflection settings. The [active passes](rendering.md) also depend on resources and runtime support. |

## Discover levels and resolve paths

[SceneLoader::listSceneNames](../engine/source/scene/source/sceneloader.cpp)
looks for `<data_root>/scenes/<level>/<level>.json` and sorts the matching
names. For example, the file for `cornell_box` is
[scenes/cornell_box/cornell_box.json](../samples/borealshowcase/data/scenes/cornell_box/cornell_box.json).
Changing only the JSON `name` leaves the discovery path unchanged.

| Field | Resolution |
|---|---|
| Model `name` with a level `scene_path` | `<data_root>/scenes/<scene_path>/models/<name>`. Cornell Box loads `data/scenes/cornell_box/models/cornell_box.glb`. |
| Model `name` with empty or omitted `scene_path` | `<data_root>/scenes/models/<name>` |
| Model `path` | Takes precedence over `name`. The loader passes the path directly to the resource manager. A relative path depends on the working directory. |
| `environment` | Relative to the data root. Cornell Box uses `data/environments/cornell_black.hdr`. |
| Terrain material, cover and foliage assets | Keep the model files under the data root. See [BorealTerrain](../samples/borealterrain/README.md) for authoring and storage. |

The [Deploy staging script](../engine/deploy/stage_scene.ps1) resolves
relative model paths from the project and rewrites packaged references.
Check the [package format restrictions](build.md#select-levels) before
using external assets.

## Read a scene

The following model entry comes from
[motion_vectors.json](../samples/borealshowcase/data/scenes/motion_vectors/motion_vectors.json).
The scene sets `scene_path` to `motion_vectors`, so this entry reuses the
same glTF box as the floor and the stationary box.

```json
{
  "name": "box.gltf",
  "position": [0, 0.6, -0.8],
  "rotation_euler_degrees": [0, 25, 0],
  "translation_amplitude": [1.4, 0, 0],
  "translation_period_seconds": 4
}
```

- **Models.** Use a `models` array. Each entry can set `actor_name`,
  `position`, `rotation_euler_degrees` and `scale`. A translation amplitude
  and period animate the box along X. An explicit `"models": []` creates a
  level without model actors. Omitting the key enables legacy single-model
  loading and the fallback actor. A referenced model with no imported
  primitives fails the load.
- **Hierarchy.** Set `node_transforms` to `"gltf"` to use imported node
  transforms. Each `node_transform_overrides` entry identifies a node by
  `index` and supplies `local_position`. Optional fields include
  `rotation_offset_degrees` and `scale_multiplier`.
- **Camera.** The samples use `type: "fps"` with `eye`, `target`, optional
  `up`, `fov_degrees`, `near` and `far`. The engine sets the aspect ratio
  when activating the scene. The engine's [math conventions](../engine/include/engine/math/conventions.h)
  use left-handed coordinates, column vectors and column-major matrices.
- **Lights.** Cornell Box sets `directional_light` to `null`, supplies one
  entry in `point_lights` and sets `diffuse_ibl_intensity` to zero. The
  motion scene uses `direction_to_light` and `intensity`. Use
  `exposure_ev` for scene exposure and `"sky_sun": "off"` to hide the sun disk.

See [level storage](../editor/source/levelstorage.cpp) for editor writes,
[engine startup and activation](../engine/source/engine/source/engine.cpp)
for runtime behavior and [level transitions](level-transitions.md) for
handling failed requests and resetting the active level.
