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
- **New Project** needs an unused destination folder. It copies the starter
  settings, input and empty scene from the editor output, then generates the
  descriptor, C++ entry point and Visual Studio solution. The solution references
  this engine checkout. Open it, restore packages and select the game as the
  startup project to run the game code.

## Navigate the viewport

Hold the right mouse button over the image to fly with the project's camera
bindings. Turn the mouse wheel while holding it to adjust travel speed.
Drag the sidebar divider to resize the viewport. The editor camera moves
independently of the level camera used for Play.

Select a model, point light or camera and press **F** to frame it. Use
**View > Render Target** to inspect a buffer and return to **Final** for
viewport picking and object placement. **View > Isolate Selected Mesh** limits
the preview to your selection. **Camera Guide**, **Light Guides** and
**Shadow Coverage** help position the camera and lights.

## Browse project assets

Choose **Tools > Asset Browser** to index the current data directory in the
background. The first scan writes missing `.meta` files. Keep them alongside
the sources in version control. Search by name, type or GUID, inspect
dependencies and choose **Place model** to start viewport placement.
On levels with terrain, click the terrain to place the model. Otherwise the
pivot follows the nearest opaque mesh under the cursor or the ground plane
when the ray misses. Press **Esc** to finish. Saving updates the browser index.
Use **Refresh** after changing files outside the editor.
See [project assets](assets.md) before moving existing content.

## Author a level

1. Choose **Scene > New Level...** or **Scene > Open Level**. The current level
   stays open if the switch fails.
2. Choose **Scene > Add Model...** to keep the existing camera and lighting.
   **Add Model with Camera and Light...** also applies supported camera and
   directional light data from the file. The default Assimp build accepts GLB,
   glTF, OBJ and FBX. The TinyGLTF build accepts GLB and glTF.
3. Select a model in the viewport or expand its hierarchy in **Outliner**.
   Search by name, create folders and use **Move to Folder** to organize models.
   Edit transforms in **Details** or use Move, Rotate and Scale. Grid spacing
   and the translation snap step are independent.
4. Use **Scene > Add Object** for a directional light, fog, a sky environment
   or a camera. Under **Outliner > Lighting**, add point or area lights. The
   editor saves area-light and fog properties. Rendering both effects is pending.
5. Use **Edit** to see which operation is available for **Undo** (**Ctrl+Z**)
   or **Redo** (**Ctrl+Y** or **Ctrl+Shift+Z**). Choose **Scene > Save Level**
   (**Ctrl+S**) to write the level. **Set as Startup Level** updates the project
   settings. See [Scenes](scenes.md) for file locations and model paths.

The editor prompts for unsaved changes when switching levels or closing.
**Scene > Delete Level** renames the selected JSON file to `.json.deleted`
and keeps the assets. The open and startup levels are protected.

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
