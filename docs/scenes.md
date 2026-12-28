# Projects, settings and scenes

A project selects a settings file. The settings select a data directory and
a startup level. Each level describes the scene and refers to its assets.
Use the [editor](editor.md#author-a-level) to create and save levels or
use the source examples below for legacy imports.

An editable binary level lives at `data/scenes/<name>.bscene`. Its
GUID stays the same across saves. Dependencies resolve against the project's
binary asset index. Both the editor and the runtime prefer the binary level
when a legacy JSON file has the same name. See [binary assets](assets.md).

## Try a different startup level

After a [Release build](build.md#build-the-solution), run this from the
repository root. It opens the motion vectors level for one session and
leaves the normal Sponza startup settings intact.

```powershell
Set-Location .\samples\borealshowcase
.\build\bin\x64\Release\BorealShowcase.exe --settings config/motion_vectors_settings.json
```

Compare the [motion vectors preset](../samples/borealshowcase/config/motion_vectors_settings.json)
with the [default settings](../samples/borealshowcase/config/settings.json).
Press **F6** to change levels at runtime. Use **Set as Startup Level** in
the editor for a persistent change.

## Find the settings and data

The editor reads a project descriptor such as
[BorealShowcase.borealproject](../samples/borealshowcase/BorealShowcase.borealproject).

```text
BorealProject 1
config/settings.json
engine_version 0.1.0-dev
```

The third line is optional. New scenes include `"format_version": 1` and
`"engine_version": "0.1.0-dev"` at the root. The editor adds these fields to
legacy scenes on explicit save. See [file compatibility](file-formats.md)
for the rules used by the editor, runtime and Deploy.

Standalone games default to `config/settings.json`. Older projects can still use
`data/settings.json` when the default file is absent. Input bindings are resolved
beside the selected settings file, then in `config/`, then under the data root. The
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
| `data_root_path` | Root for scenes, assets and project shaders. Both samples use `data`. |
| `default_scene_name` | Level directory and JSON file stem, such as `intel_sponza`. |
| `input_config_name` | Input file stem. The value `input` selects [config/input.json](../samples/borealshowcase/config/input.json). |
| `window_name`, `window_width`, `window_height` | Title and initial window size. For standalone rendering the engine takes the actual render dimensions from the swap chain, overriding `render_width` and `render_height` at startup. |
| `ambient_occlusion`, `screen_space_reflections`, `software_specular_reflections`, `software_specular_ssr_fallback` | Showcase selects XeGTAO and enables hybrid reflection settings. The [active passes](rendering.md) also depend on resources and runtime support. |

## Discover levels and resolve paths

[SceneLoader::listSceneNames](../engine/source/scene/source/sceneloader.cpp)
looks for `<data_root>/scenes/<level>.bscene` first. Older projects can still use nested
`scenes/<level>/<level>.bscene` or `scenes/<level>/<level>.json` files.
For example, the optional import input for `cornell_box_spheres` is
[scenes/cornell_box_spheres/cornell_box_spheres.json](../samples/borealshowcase/authoring/scenes/cornell_box_spheres/cornell_box_spheres.json).
Changing only the JSON `name` leaves the discovery path unchanged.

| Field | Resolution |
|---|---|
| Model `name` with a level `scene_path` | `<data_root>/scenes/<scene_path>/models/<name>`. Cornell Box loads `data/scenes/cornell_box_spheres/models/cornell_box_spheres.glb`. |
| Model `name` with empty or omitted `scene_path` | `<data_root>/scenes/models/<name>` |
| Model `path` | Takes precedence over `name`. The loader passes the path directly to the resource manager. A relative path depends on the working directory. |
| `environment` | Relative to the data root. Cornell Box uses `data/environments/cornell_black.hdr`. |
| Terrain material, cover and foliage assets | Keep the model files under the data root. See [BorealTerrain](../samples/borealterrain/README.md) for authoring and storage. |

The [Deploy staging script](../engine/deploy/stage_scene.ps1) resolves
relative model paths from the project and rewrites packaged references.
Check the [package format restrictions](build.md#select-levels) before
using external assets.

## Transform hierarchy

The optional `transform_groups` array stores pivot objects with `object_id`,
`name`, world `position`, quaternion `rotation_xyzw` and a positive uniform
`scale`. Groups, mesh placements and standalone lights may reference a group by
`parent_id`. Omit it for roots. The loader resolves links after constructing
all objects and rejects missing parents, duplicate IDs and cycles.

World poses remain the serialized source of truth for these scene records.
The editor derives local poses from the parent inverse on demand. A parent
edit applies the change to every descendant once through the existing mesh
transform and point light paths. See the [lamp example](editor.md#build-a-lamp-with-transform-groups).

## Light components

A mesh actor owns one MeshRendererComponent and may also own one
PointLightComponent and one AreaLightComponent. Both light types can
coexist. Standalone lights use a LightActor with the same component types.

The point_lights and area_lights arrays each support two record layouts.

| Record | Identity | Space |
| --- | --- | --- |
| Standalone | object_id, component_id, optional parent_id | World |
| Attached | owner_id, component_id | Local to the mesh placement |

The loader resolves owner_id against mesh object IDs after loading the
placements. An attachment inherits the owner's hierarchy. Mixing owner_id
with object_id or parent_id, repeating a light type on the same owner,
or referencing an unknown owner fails validation. Files with attachments
require a reader that understands owner_id.

Scene::getPointLights() and Scene::getAreaLights() return snapshots.
Use Scene::updateLight for a world-space edit and setLocalLight on the
component for a local edit. Structural edits invalidate the component index.
The renderer collects world-space point lights from that index each frame.
Area light rendering remains pending.

## Read a scene

Mesh placements and standalone lights carry two scene-local GUIDs. `object_id` identifies the placement and `component_id` identifies its renderer or light. Multiple placements may reference the same asset. Renaming or reordering a record preserves both IDs. Play copies them into its own scene. A new placement receives fresh IDs.

Legacy records may omit both fields. The loader generates the pair in memory and the editor persists it on explicit save. Until then, another load may generate different IDs. A partial pair, malformed GUID or duplicate within either ID namespace prevents loading or saving.

The following model entry comes from
[motion_vectors.json](../samples/borealshowcase/authoring/scenes/motion_vectors/motion_vectors.json).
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
