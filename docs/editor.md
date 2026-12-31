# Editor workflow

## Open a project

Build [BorealEngine.slnx](../engine/BorealEngine.slnx) in Debug or Release x64,
select **Editor** as the startup project and press **F5**. You can also launch
`editor/build/bin/x64/<Configuration>/Editor.exe`. The Deploy configuration
skips the editor. See the [build guide](build.md) for prerequisites.

- **Boreal Showcase** opens the rendering sample when the browser finds it in
  the checkout. Fetch the [Intel Sponza assets](../samples/borealshowcase/README.md#intel-sponza)
  before opening its startup level.
- **Open Project** accepts a `.borealproject` descriptor, including
  [BorealTerrain](../samples/borealterrain/BorealTerrain.borealproject).
  **Recent Projects** lists up to five projects.
- **New Project** creates a folder with the chosen name. Choose an unused name.
  The folder contains a `.borealproject` descriptor, starter settings and input in
  `config/`, an empty level in `data/scenes/empty.bscene` and a `.gitignore`.
  Move the entire folder together. Open its descriptor to resume editing.
- When the Editor finds `engine/BorealEngine.slnx` in a parent checkout, **New
  Project** also generates C++ sources and a Visual Studio solution that references
  the checkout. Restore packages and select the game as the startup project to run
  its C++ code. A standalone Editor installation supports scene editing and Play.
  Building a game from C++ requires the [engine checkout](build.md).

## Recover unsaved edits after a rendering failure

If rendering stops unexpectedly, the Editor stops Play and uses Windows
dialogs to offer to save a modified model and then the current level.
A failed save returns to the prompt. Choose **Yes** to retry or **No** to
discard those changes. The Editor exits with a failure code even when
saving succeeds. Reopen the project to resume editing.

## Navigate the viewport

Left-click a model to select it. Right-click a model to open its actions.
Drag or hold the right mouse button over the image to fly with the project's camera
bindings. Turn the mouse wheel while holding it to adjust travel speed.
Drag the sidebar divider to resize the viewport. The editor camera moves
independently of the level camera used for Play.

The editor keeps grid visibility, grid spacing, snapping, snap distance, camera
and light guides, and shadow coverage in `%LOCALAPPDATA%\BorealEditor\layout.ini`.
These preferences follow the user across projects. Snapping starts off in a
fresh profile. If you change the viewport camera speed, the editor remembers it
on exit. The scene camera's movement settings stay in the level. Render target
selection and mesh isolation last only for the current editing session.

Select a model, point light or camera and press **F** to frame it. Use
**View > Render Target** to inspect a buffer and return to **Final** for
viewport picking and object placement. **View > Isolate Selected Mesh** limits
the preview to your selection. **View > Camera** groups camera speed, the guide and scene camera settings.
Select a light marker or scene camera and use Move to translate it.
**Light Guides** and **Shadow Coverage** help position the camera and lights.
The viewport toolbar wraps onto additional rows when you widen the sidebar
or shrink the editor window.

Use **Tools > Reload Shaders** after editing HLSL. The editor continues to
draw with the last working pipelines while the replacements compile. Check
`ShaderReload` and `DXC` in the log for failures. Fix the source and request
another reload to retry. Changes to shared C++ and HLSL contracts require
a rebuild and restart.

## Browse project assets

Choose **Tools > Asset Browser** to index the current data directory in the
background. Binary levels use a read-only scan. Double-click a mesh to inspect its
geometry and use **Place mesh** to position a single primitive.
Double-click a material to follow its texture references. Legacy source projects
still create missing import metadata.
On levels with terrain, click the terrain to place the model. Otherwise the
pivot follows the nearest opaque mesh under the cursor or the ground plane
when the ray misses. Press **Esc** to finish. Saving updates the browser index.
Use **Refresh** after changing files outside the editor. If a background
preview fails to start, browsing remains available. Refreshing the index
also resumes previews.
Use [the right-click menu](assets.md#organize-binary-assets) to create folders,
rename, move or recoverably delete binary assets. Search spans all folders.

## Author a level

1. Choose **Scene > New Level...** or **Scene > Open Level**. The current level
   stays open if the switch fails.
2. Right-click in **Outliner**, choose **Add Mesh...** and select a project `.bmesh`. The editor
   resolves the default material. You can also use **Place mesh**
   in the Asset Browser. Cameras and lights are stored on the scene. For a
   legacy JSON level, the source importer still supports model files.
3. Select a model in the viewport or expand its hierarchy in **Outliner**.
   Search stays above the scrolling tree. The right side of each row shows
   the object type, instance number or camera mode. Hover over shortened names
   to see the full name. Search still matches the full name.
   Create folders and use **Move to Folder** to organize models.
   Edit transforms in **Details** or use Move, Rotate and Scale. Grid spacing
   and the translation snap step are independent. Snapping starts disabled.
   Ctrl-click model roots in the viewport or Outliner to toggle individual
   models. Transform the selection with a shared gizmo. Undo restores all
   affected models. Mesh and material changes in Details affect only the
   selected placement and offer products from its source asset.
   In **Details**, select the root for placement and mobility, a light for
   lighting controls, or a mesh renderer for its local transform and asset
   bindings. Click a mesh or material thumbnail to enlarge it. Use the
   dropdown beneath each thumbnail to change the binding. Hover over an
   entry for a larger preview. Material spheres approximate the base color,
   normal, roughness and metallic maps under fixed studio lighting.
4. Right-click in **Outliner** and choose **Add Object** for a directional light, fog, a sky environment
   or a camera. Use the same context menu for point and area lights. The
   editor saves area-light and fog properties. Rendering both effects is pending.
   Select **Sky Environment** to preview the HDR panorama on binary levels,
   replace it with **Choose HDR...**, or adjust **Lighting > Diffuse IBL**.
   Fog groups color and density separately from base height and falloff.
   Selecting **Terrain** shows grid dimensions and ground material controls.
   **Tools > Open Terrain Editor** in Details opens the sculpting tools.
5. Use **Edit** to see which operation is available for **Undo** (**Ctrl+Z**)
   or **Redo** (**Ctrl+Y** or **Ctrl+Shift+Z**). Choose **Scene > Save Level**
   (**Ctrl+S**) to write the level. **Set as Startup Level** updates the project
   settings. See [Scenes](scenes.md) for file locations and model paths.

The editor prompts for unsaved changes when switching levels or closing.
**Scene > Delete Level** appends `.deleted` to the level filename
and keeps the assets. The open and startup levels are protected.

## Import and edit a model

1. In a binary project, open **Asset Browser** and choose the destination folder.
   **Import...** accepts GLB, glTF, OBJ and FBX. Choose a new folder name, scale
   and pivot (base, center or source origin). Materials with textures and point
   lights are optional. Meshes include their prepared LODs. The importer resolves
   the new products before publishing the folder and never replaces a folder.
2. Right-click the resulting `.bmodel` and choose **Open in Model Editor**.
   Inspect the geometry preview, choose meshes and materials from the same import,
   and edit transforms, mobility and lights. Save updates the asset for future
   placements. Existing level objects keep their own values.
3. Choose **Place model** in the browser or **Add Model...** in Outliner.
   Place the object in the viewport and exit Place Objects mode. Click any opaque
   part to select the complete model. The gizmo is centered on its world bounds.
   The selection overlay blends the hidden part over foreground surfaces.
4. Click the selected model again for **Duplicate**, **Rename**, **Focus** and
   **Delete**. Their shortcuts are Ctrl+D, F2, F and Delete. Duplicating copies
   component values and assigns new identities. Siblings from one model share an
   expandable Outliner row, while each placement keeps its own world transform.
   This grouping does not introduce an extra transform parent.

## Inspect models in Outliner

Drag the divider beside the viewport to resize **Outliner** and **Details** together.
The editor saves the width in `%LOCALAPPDATA%\BorealEditor\layout.ini` when you
release the divider and restores it across projects using the current DPI scale.
Drag the horizontal divider between **Outliner** and **Details** to redistribute
the sidebar height. The editor restores this proportion when you reopen a project.
Drag the divider between **Name** and **Type** in the Outliner header to adjust
the column proportions. The editor remembers the split independently of the sidebar width.

Open **intel_sponza > Models > 1st_floor > arch_stones_01**. Select the blue
model row to move its entire branch. Expand it to select a mesh, then choose
**Mesh Renderer** to inspect its material. Attached lights open their own
properties. Search keeps the matching path visible, including parent groups.

In **village_street > Models > Lighting**, expand the Street Lamp family to
select one of 22 independent lamps. Each placement pairs a frame and glass.
The source model lives at `models/village_street/lighting/street_lamp.bmodel`.
The glass retains its original material. There is no extra point light.
Under **Buildings**, each house includes its own roof, facade and windows.

In **test_pbr_material > Models**, expand a material category such as
**Roughness** and select a sphere. Labels and the platform have their own
model roots, so moving a sample leaves the rest of the chart in place.

**Add Model...** starts viewport placement of a .bmodel. Each placement owns
its objects and component IDs. The editor_model flag only marks the root in
Outliner. The level needs no model file at runtime. Meshes from the same
source share a material and texture table during level loading.

## Build a lamp with transform groups

1. In **Outliner**, use **Right-click > New Transform Group** twice to create StreetLamp
   and Head. Leave StreetLamp at the origin. Set Head's Y position to 3 m,
   then choose StreetLamp under **Details > Hierarchy > Parent**.
2. Place a pole mesh and select StreetLamp as its parent. Parent two more
   mesh placements and a point light to Head. In **Local**, set an offset
   of 1 m on X for the light so its motion is easy to see.
3. Rotate Head by 180 degrees around Y. The light and both child meshes
   move with it. The pole stays still. Move StreetLamp to move all parts.
4. Save and reopen the level. To detach a child without moving it, choose
   **World** in the parent list. Only empty groups can be removed.

Select a model root for its uniform scale and pose. Its component tree opens
on the root the first time you select a model. Use **Rendering** to change
mobility across the model and **Hierarchy** for parenting and export.
For lights, **Transform** shows only the relevant axes. **Light** contains
color, intensity and shape. Point and directional lights have separate
**Shadows** settings. For the scene camera, **Projection** contains vertical
FOV and clipping distances. FPS cameras also have **Movement** settings.

For a child mesh, select its object in Outliner. **Transform** switches between
local and world coordinates. Drag an axis field or Ctrl-click to type a value.
**Rendering** contains mobility. **Hierarchy** contains the parent picker and
component actions. For imported nodes, **Import Data** shows the original
local matrix separately from editable offsets.
Groups use positive uniform scale to keep rotated descendants free of shear.
Grid snapping keeps translation handles aligned with world axes. Point lights
inherit position, retaining their radius and intensity. Existing Outliner
folders only organize objects. Parenting determines the transform hierarchy.

### Attach light components to the lamp

Select the housing mesh itself in Outliner. In **Details > Hierarchy**, use
**Add Component** to add a **Point Light**. Select it in the component tree and set **Local Transform > Position** to
(0, -0.2, 0) and intensity to 12. Add **Area Light** on the same mesh to
edit its size and local orientation. Area lights are authoring data only.

Rotate Head and check that the point marker follows the housing. If the
standalone light from the previous example is still present it remains a
separate source. Remove it if the lamp should emit only once. Save, reopen
and inspect the housing. Removing a light component preserves the mesh
and the other component. Undo restores the removed component.

### Save and place a reusable model

1. Open a binary level. In the Asset Browser, navigate to the destination
   folder. In the Outliner select the StreetLamp transform group.
2. Choose **Details > Hierarchy > Save as Model...**, enter StreetLamp and click
   **Save .bmodel**. Choose a new name for each export. The group must
   contain at least one directly placed .bmesh. Imported level hierarchies
   cannot be exported as a single mesh.
3. Open another binary level in the same project. Double-click the model
   tile in the Asset Browser to show its details, then click **Place model**.
   Move the pointer over the viewport. Click to place each copy, then press
   Esc. The preview shows the meshes. Lights activate when placed.
4. Select each new root to move the assembly. Undo and redo operate on one
   placement. Save the destination level normally.

Copies share mesh and material assets. Each placed hierarchy has its own
object and component IDs. Changing or removing the source .bmodel has no
effect on placed copies. Keep the referenced meshes and materials available.

## Terrain and placement

- **Tools > Terrain Editor** creates flat terrain or imports a 16-bit grayscale
  PNG at 257 × 257 or 513 × 513 pixels. Sculpt, flatten, smooth, dig trenches,
  stamp craters or paint the cover mask.
- **Tools > Place Objects** previews a model at the terrain hit point. Choose a
  model, click to place each copy and press **Esc** to finish.
- **Tools > Foliage** paints or erases grass instances. The
  [BorealTerrain guide](../samples/borealterrain/README.md) includes example
  heightmaps, materials, foliage and exercises for saving terrain edits.

## Play

Choose **Play > Play in Viewport** or **Play Fullscreen** to simulate a copy
of the open scene. Focus the viewport for input. **Stop** or **Esc** restores
the editing session. If the original Play copy has changed terrain, **Play >
Stop and Keep Terrain Changes** transfers that terrain as one undoable edit.
Switching to another level during Play ends eligibility for this operation.

The editor runs the Showcase level menu for BorealShowcase and the terrain
interaction callback for other projects. To exercise a generated game's own
update loop, run its executable from its solution.

## Package

**Scene > Package Level...** builds the active saved level. **Package Project...**
lets you choose several levels and a startup level. If the commands are
unavailable, check for a matching `.slnx` and `.vcxproj` beside the project
descriptor. The project must import `applicationdeploy.targets`.

Use **Open Build Log**, **Open Package Folder** or **Run** in the
**Deploy Package** window. The package lives under the project directory in
`build/bin/x64/Deploy-<level>/` or `build/bin/x64/DeployProject/`.
Copy the entire output directory. Selected-level staging supports GLB, glTF
and OBJ, including local resources within the model directory. Convert FBX
models before packaging. See [Build a Deploy package](build.md#build-a-deploy-package)
for command-line options and runtime dependencies.

## Implementation references

- [Project browser and Play callbacks](../editor/source/projectbrowser.cpp)
- [Workspace and edit controls](../editor/source/editorworkspace.cpp)
- [Level persistence](../editor/source/levelstorage.cpp)
- [Generated projects](../editor/source/projectgenerator.cpp)
- [Packaging UI and build process](../editor/source/levelpackager.cpp)
- [Source Sans 3 font license](../editor/assets/fonts/LICENSE-source-sans.md)
