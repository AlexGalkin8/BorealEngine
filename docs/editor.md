# Editor workflow

This guide describes the implementation at `353e0e3`. See [Build](../README.md#build) for prerequisites and [current state](current-state.md) for verification limits.

## Open a project

Build `engine/BorealEngine.slnx` in Debug or Release x64 and run **Editor**. Deploy skips the editor.
Select **Editor** as the startup project in Visual Studio. The build stages settings, input bindings and an empty startup scene beside `Editor.exe`.
The startup browser can open BorealShowcase, an existing project, a recent project, or create a new one.

**New Project** generates a project descriptor, initial scene and C++ starter solution with Debug, Release and Deploy configurations. The generated solution refers to this engine checkout; it is not a standalone engine SDK.
Build the engine dependencies before opening the generated `.slnx` in Visual Studio. Select the generated game as the startup project and press F5.

## Navigate the viewport

Drag the divider beside Viewport to resize it. Hold the right mouse button over the image to look around and move with the project's camera bindings. See [Showcase controls](running-showcase.md#controls) for the sample defaults.

## Author a level

1. Choose **Scene > New Level** or **Open Level**. The editor shows a loading
   window while the target level is prepared. The current level stays open if
   the switch fails.
2. Use **Add Model** for GLB, glTF, OBJ or FBX assets. Select an instance in Outliner or click it in the viewport. Imported model hierarchy is retained for inspection.
3. Edit position, rotation and scale in Details or use the Move, Rotate and Scale gizmos. Move uses world axes. Actor rotation uses world axes, while imported node rotation and scaling use local axes.
4. Use **Ctrl+Z** to undo and **Ctrl+Y** or **Ctrl+Shift+Z** to redo edits.
5. Use **Remove** to remove a selected instance. Use **Save Level** / **Ctrl+S**. Set the open level as the startup level when appropriate.

Unsaved changes prompt for save, discard or cancel when switching levels or closing.
**Delete Level** moves an unused level file to a `.json.deleted` backup; startup and open levels are protected.

## Play

**Play in Viewport** simulates a copy of the open scene from its game camera. Focus the viewport for game input.
**Play Fullscreen** provides a fullscreen play session. Stop or press **Esc** to return to editing.
Play uses a scene copy; it is not a promise of live code reload or persistence of simulation changes.

## Package

- **Scene > Package Level...** packages the current saved level.
- **Scene > Package Project...** selects multiple levels and a startup level.
- The **Deploy Package** window shows the background build log and can open or run the result.

Selected-level output is `build/bin/x64/Deploy-<level>/`; multi-level project output is `build/bin/x64/DeployProject/`, under the project directory.
Copy the entire staged directory. The target machine needs a compatible DirectX 12 / Shader Model 6.6 driver and the MSVC x64 runtime.

Selected-level asset staging handles GLB, glTF and OBJ with local buffers, MTL files and images within the model directory. FBX import in the editor does not imply FBX selected-level packaging support.
Missing referenced resources fail packaging. Confirm redistribution rights for every asset before sharing a package.

A generated game's Deploy build packages its startup level unless `/p:BorealDeployScene=<level>` selects another one. For multi-level packaging, pass a pipe-separated selection as `/p:BorealDeployLevels=level_a|level_b` and select the startup level with `/p:BorealDeployScene=level_a`. Quote the selection argument in PowerShell.

For build commands and Deploy behavior, see [Build a Deploy package](../README.md#build-a-deploy-package).

## Implementation references

- [Workspace and edit controls](../editor/source/editorworkspace.cpp)
- [Level persistence](../editor/source/levelstorage.cpp)
- [Generated projects](../editor/source/projectgenerator.cpp)
- [Packaging UI and build process](../editor/source/levelpackager.cpp)

## UI dependency

The editor uses [Source Sans 3](https://github.com/adobe-fonts/source-sans/releases/tag/3.052R) under the included SIL Open Font License.
