# BorealEngine

A personal C++20 game engine focused on real-time rendering with DirectX 12.
Built to explore rendering techniques, GPU resource management, and the tools used to inspect a frame.

[Build](#build) · [Run the editor](#run-the-editor) · [Run the sample](#run-the-sample-in-debug-or-release) · [Documentation](docs/README.md) · [GPU capture](docs/gpu-capture-tools.md) · [Development updates](https://x.com/alexandgalkin)

![BorealEngine editor with viewport, Outliner, transform gizmo and object properties](docs/images/editor-workspace.png)

*BorealEngine editor: material-test scene, model hierarchy, transform gizmo and object properties. Artwork: ft-lab, CC0. [Capture details and credits](docs/images/README.md).*

## Editor and runtime

BorealEngine now includes a Dear ImGui level editor and a separate BorealShowcase sample.

- Create or reopen projects, generate a C++ game solution, and author multiple levels.
- Select objects in the viewport or Outliner, inspect imported model hierarchy, and edit transforms with ImGuizmo.
- Save levels, undo/redo edits, and play a copy of the scene in the viewport or fullscreen.
- Package one level or a multi-level project into a Windows x64 Deploy build.
- Request level changes from game code. Worker jobs import the next scene and prepare material textures; activation waits for the graphics upload fence.

[Editor workflow](docs/editor.md) · [Level transitions](docs/level-transitions.md) · [Current state and verification scope](docs/current-state.md)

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
- Windows/DirectX 12 is the implemented backend. The editor supports static level authoring; additional platforms remain future directions.
- Background level preparation does not guarantee hitch-free transitions: GPU resource creation and activation still run on the engine thread.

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

Install CMake 4.2 or newer and the Visual Studio **C++ CMake tools for Windows**
component. MSBuild builds Assimp from the pinned
`engine/third_party/assimp/source` submodule when the selected configuration
has no complete installation. It also builds RmlUi and FreeType as needed.
To build Assimp ahead of time, use:

```powershell
.\scripts\build_assimp.ps1
```

The script builds the x64 Debug and Release variants. Use `-Configuration Debug` or
`-Configuration Release` for a single variant.

Debug and Release builds download the pinned FidelityFX SDK and build Brixelizer
when the runtime is missing. MSBuild stages the runtime and shader includes beside the executable.
Use `/p:BorealUseBrixelizer=false` to build without it.

Open the solution for the application you want to build and restore its NuGet packages,
and select **Debug | x64** or **Release | x64**.

- [BorealEngine.slnx](engine/BorealEngine.slnx) builds the engine and editor.
- [BorealShowcase.slnx](samples/borealshowcase/BorealShowcase.slnx) builds the sample and its engine dependencies.
- [BorealTerrain](samples/borealterrain/README.md) is the development sample for deformable terrain.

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

Open the sample solution, select **Deploy | x64** in Visual Studio, and choose
**Build Solution**. Deploy uses the Release build of Assimp. From Developer
PowerShell:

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

Build `engine/BorealEngine.slnx` in Debug or Release x64 and run **Editor**.
Open BorealShowcase or create a project, then author levels and enter Play.
See the [editor guide](docs/editor.md) for project setup, controls, level editing and packaging.

## Change levels from game code

Use `Engine::requestSceneChange` to request a level change and query its status.
See [runtime level transitions](docs/level-transitions.md) for the API, worker preparation and GPU upload synchronization.

## Run the sample in Debug or Release

Open `samples/borealshowcase/BorealShowcase.slnx` and run **BorealShowcase**.
See the [Showcase guide](docs/running-showcase.md) for launch setup, scene selection and tools.

### Controls

See [Showcase controls](docs/running-showcase.md#controls) for camera bindings and shortcuts.

## Architecture

| Module | Purpose |
|---|---|
| core | Fundamental types, utilities, CPU asset import, and worker jobs |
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
├── editor/                     Project browser, level authoring, and packaging UI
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
