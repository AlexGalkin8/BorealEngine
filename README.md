# BorealEngine

A personal C++20 game engine focused on real-time rendering with DirectX 12.
Built to explore rendering techniques, GPU resource management, and the tools used to inspect a frame.

[Build](#build) · [Run the sample](#run-the-sample) · [Documentation](docs/README.md) · [GPU capture](docs/gpu-capture-tools.md) · [Development updates](https://x.com/alexandgalkin)

![PBR material test rendered in BorealEngine](docs/images/pbr-materials.png)

*PBR material test rendered in BorealEngine. Artwork: ft-lab, CC0. [Capture details and credits](docs/images/README.md).*

## Rendering

| Area | Implemented features |
|---|---|
| Pipeline | Depth prepass, G-buffer, deferred PBR lighting, and forward translucency |
| Materials | Metallic-roughness materials, normal and occlusion maps, emissive, vertex colors, alpha blending, double-sided and unlit shading, texture transforms, and mip chains |
| Shadows | Directional shadow maps, three cascades with blended transitions, PCF and PCSS filtering |
| Anti-aliasing | FXAA and TAA; raster and compute TAA implementations, motion vectors, jitter, and history reprojection |
| Ambient occlusion | Raster and compute SSAO with depth/normal-aware filtering |
| Exposure | GPU log-luminance histogram metering and manual EV control |
| Assets | Assimp import paths for glTF/GLB, OBJ, and FBX; optional TinyGLTF backend for glTF/GLB |
| Debugging | Dear ImGui pass controls, ordered CPU/GPU timing trees, debug views, PIX and RenderDoc frame capture, and named GPU events |

### A closer look

![Alpha blending and material close-up](docs/images/alpha-blending.png)

*Fresh close-up of alpha-blended materials; native render with a caption appended.*

![PCF and PCSS directional shadow comparison](docs/images/shadow-filtering.png)

*Matched PCF/PCSS captures with native-resolution detail crops. The 5-degree light source setting is used to make the filtering difference visible.*

## Project status

Under active development. APIs and asset formats may change. The screenshots are recorded development results, not a compatibility suite or performance benchmark.

- Model import is currently demonstrated with static assets; format-specific material coverage varies.
- Auto exposure applies the target EV immediately; gradual eye adaptation is pending.
- TAA and SSAO still need broader camera-motion and scene coverage.
- Windows/DirectX 12 is the implemented backend. A scene editor and additional platforms are future directions.

See the [roadmap](agent/Roadmap.md) and [project brief](agent/ProjectBrief.md) for planned work.

## Documentation

See the [documentation index](docs/README.md) for sample guides, developer references, and upcoming pages.

## Build

### Requirements

- Windows 10/11, x64, with a DirectX 12-capable GPU and driver.
- Visual Studio 2026 with **Desktop development with C++** and the **MSVC v145** toolset.
- Windows SDK with DirectX 12 headers and libraries, including `dxcapi.h`; Shader Model 6.6 support is required by the current shaders.
- Git with submodule support.

The Visual Studio projects use C++20 and provide Debug, Release, and Deploy configurations for x64.

### Get the sources

```powershell
git clone --recurse-submodules https://github.com/AlexGalkin8/BorealEngine.git
cd BorealEngine
```

For an existing checkout, initialize the Assimp and TinyGLTF submodules:

```powershell
git submodule update --init --recursive
```

### Build the solution

Install CMake and the Visual Studio **C++ CMake tools for Windows** component,
then build Assimp from the pinned `engine/third_party/assimp/source` submodule:

```powershell
.\scripts\build_assimp.ps1
```

The script builds the x64 Debug and Release variants. Use `-Configuration Debug` or
`-Configuration Release` for a single variant.

Open the solution for the application you want to build and restore its NuGet packages,
and select **Debug | x64** or **Release | x64**.

- [BorealEngine.slnx](engine/BorealEngine.slnx) builds the engine and editor.
- [BorealShowcase.slnx](samples/borealshowcase/BorealShowcase.slnx) builds the sample and its engine dependencies.

Alternatively, run these commands from **Developer PowerShell for Visual Studio 2026** at the repository root:

```powershell
msbuild engine/BorealEngine.slnx /restore /p:RestorePackagesConfig=true /m /p:Configuration=Debug /p:Platform=x64
msbuild engine/BorealEngine.slnx /restore /p:RestorePackagesConfig=true /m /p:Configuration=Release /p:Platform=x64
msbuild samples/borealshowcase/BorealShowcase.slnx /restore /p:RestorePackagesConfig=true /m /p:Configuration=Release /p:Platform=x64
```

Assimp is the default model importer for `.gltf`, `.glb`, `.obj` and `.fbx`.
To build with the TinyGLTF importer, add `/p:BorealUseAssimp=false` to the
MSBuild command. This defines `BOREAL_USE_ASSIMP=0` and enables glTF/GLB import.

Use the checked-in solutions for BorealEngine and Showcase. Generate solutions for new games from the editor's project browser.

### Build a Deploy package

Build Release Assimp with `scripts/build_assimp.ps1 -Configuration Release`, then open the sample solution and select
**Deploy | x64** in Visual Studio and choose **Build Solution**. From Developer PowerShell:

```powershell
msbuild samples/borealshowcase/BorealShowcase.slnx /m:1 /p:Configuration=Deploy /p:Platform=x64
```

The package is staged in `samples/borealshowcase/build/bin/x64/Deploy/`. Copy the entire
directory to run it on another compatible machine. It requires the
[Microsoft Visual C++ v14 x64 Redistributable](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist/)
and a D3D12 driver with Shader Model 6.6. Launch `BorealShowcase.exe` from any working
directory, or use `BorealShowcase.exe --settings data/motion_vectors_settings.json` to boot
the second packaged scene.

To package a saved Showcase level as the startup scene, pass its name from Developer PowerShell:

```powershell
msbuild samples/borealshowcase/BorealShowcase.slnx /m:1 /p:Configuration=Deploy /p:Platform=x64 /p:BorealDeployScene=606
```

The selected level is staged in `samples/borealshowcase/build/bin/x64/Deploy-606/`.
Copy the entire directory and run `BorealShowcase.exe`. The staging step rewrites the packaged
level to use local model references and copies its environment and input configuration.
Use **Scene → Package Level...** in Showcase or a project created with **New Project** to build the open level in the background.
The **Deploy Package** window provides the build log and opens or runs the finished package.
Selected-level packaging supports GLB, glTF, and OBJ models, including local buffers, material libraries, and images
within each model directory. A missing level, model, environment, or model resource fails the build.

Deploy uses MSVC speed optimization and link-time code generation. It excludes the
developer UI, PIX and RenderDoc integration, profiling instrumentation, and debug
validation. DXC compiles the packaged shaders at startup with optimizations enabled.
The default Showcase package contains `test_pbr_material` and `motion_vectors`. Deploy packages include runtime DLLs and dependency licenses.

## Run the editor

Select **Editor** as the startup project in **Debug | x64** or **Release | x64**.
The build stages the editor settings, input bindings, and an empty startup scene next to Editor.exe.
`Editor.exe` opens a project browser. Choose the showcase, open a project from disk,
reopen a recent project, or create one from the empty scene template.

**New Project** creates the project descriptor, scene data, and a C++ starter solution
with Debug, Release, and Deploy x64 configurations. Open the generated `.slnx` in Visual Studio,
select the generated game as the startup project, and press F5. The solution builds
against the same engine checkout that the editor uses. Build the engine dependencies
listed above before building the game. A Deploy build packages the startup level unless
`/p:BorealDeployScene=<level>` selects another level. **Package Level...** uses the selected-level build
and places the game under the project folder in `build/bin/x64/Deploy-<level>/`.
Use **Scene → Package Project...** to choose multiple levels and select their startup level.
The output is staged in `build/bin/x64/DeployProject/`. The equivalent command accepts a
pipe-separated selection as `/p:BorealDeployLevels=level_a|level_b` and the startup
level as `/p:BorealDeployScene=level_a`. Quote the selection argument in PowerShell.
Drag the divider beside the Viewport to resize it. Hold the right mouse button over
its image to look around and move with the project's camera bindings.
Select a static mesh in Outliner to edit its position, rotation, and scale in Details.
Use **Add Model** to reference a GLB, glTF, OBJ, or FBX file from disk, and **Remove** to remove the selected instance.
Use the **Move**, **Rotate**, and **Scale** icons in the viewport toolbar to edit the selected object with ImGuizmo.
The editor uses [Source Sans 3](https://github.com/adobe-fonts/source-sans/releases/tag/3.052R) under the included SIL Open Font License.
Move and Rotate use world axes. Scale uses the object's local axes.
Use **Scene > New Level** to create an empty level and **Open Level** to switch levels.
**Delete Level** moves an unused level file to a `.json.deleted` backup. The startup and open levels are protected.
Use **Save Level** (Ctrl+S) to persist model instances and transforms. When switching
levels or closing the editor with unsaved changes, choose whether to save, discard,
or cancel. **Set as Startup Level** makes the current level the game's default.

Choose **Play in Viewport** from the top menu or select **Play** in the viewport toolbar to simulate a copy of the open scene from
its game camera. Focus the viewport to use the game's input bindings. Select
**Stop** or press **Esc** to return to the edit camera and scene.
The Deploy solution configuration skips the editor.

### Change levels from game code

Pass a game-update callback to `Engine::run` to receive the engine and frame delta in seconds.
Call `requestSceneChange("next_level")` on the engine thread from the callback or game code.
A request returns `kPending` when accepted or `kInvalidName` when rejected. A rejected request
leaves the latest accepted request intact. The engine processes requests between frames. The job manager
imports one scene at a time on its worker pool while the current level remains active.
Texture packing and mip generation run as separate jobs. The renderer submits the model texture uploads
as one graphics-queue batch and keeps the current scene active until the batch fence completes. Only the
latest accepted request can activate a scene. On shutdown the engine waits for an in-progress import.
Use `getLastSceneChangeResult()` to read the level name and status
(`kPending`, `kSucceeded`, or `kLoadFailed`). The initial status is `kNone`.
Requesting the active level succeeds without a reload. A failed load keeps the current level active
and reports the cause through the engine log. Use `getActiveSceneName()` to read the active level.
In Deploy, include each destination level in the package.

## Run the sample in Debug or Release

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

### Tools

See the [tools guide](docs/tools.md) for command-line commands and GPU capture.

### Controls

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

## Architecture

| Module | Purpose |
|---|---|
| core | Fundamental types, utilities, and CPU asset import |
| math | Vectors, matrices, and transforms |
| geometry | Geometry code |
| platform | Windows windowing and input |
| render | Rendering interfaces and DirectX 12 backend |
| scene | Scene objects, model resources, and cameras |
| engine | Engine setup and main loop |

## Repository structure

```text
BorealEngine/
├── agent/                      Project goals, decisions, tasks, and devlog
├── docs/                       Usage guides and saved screenshots
├── engine/
│   ├── BorealEngine.slnx       Main Visual Studio solution
│   ├── include/engine/         Public headers
│   ├── source/                 Engine modules
│   ├── shaders/                HLSL sources
│   └── third_party/            Dependencies, including the Assimp and TinyGLTF submodules
├── samples/borealshowcase/
│   ├── BorealShowcase.vcxproj   Sample application project
│   ├── source/                 Sample entry point
│   └── data/                   Settings, input bindings, scenes, and models
└── scripts/                    Helper scripts
```

## Contact

Author: [Aleksandr Galkin](https://github.com/AlexGalkin8) · [X](https://x.com/alexandgalkin)
