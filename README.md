<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="media/boreal-engine-inverse.svg">
    <img src="media/boreal-engine.svg" width="208" alt="Boreal Engine">
  </picture>
</p>

<p align="center">
  A personal C++20 game engine for Windows and DirectX 12.<br>
  Build levels in the editor, explore lighting in BorealShowcase, or deform terrain at runtime in BorealTerrain.
</p>

<p align="center">
  <a href="#build">Build</a> ·
  <a href="#run-the-editor">Run the editor</a> ·
  <a href="#run-the-sample-in-debug-or-release">Run the sample</a> ·
  <a href="docs/README.md">Documentation</a> ·
  <a href="docs/gpu-capture-tools.md">GPU capture</a> ·
  <a href="https://x.com/alexandgalkin">Development updates</a>
</p>

![BorealEngine editor with viewport, Outliner, transform gizmo and object properties](docs/images/editor-workspace.png)

*The editor shows the ft-lab material test, its model hierarchy and a selected actor. [Capture details and credits](docs/images/README.md).*

## Editor and runtime

- Create a project, import static models and author multiple levels.
  The source checkout also generates a C++ game solution.
  The default Assimp importer supports glTF, GLB, OBJ and FBX.
- Edit transforms, cameras and lights. Sculpt terrain and place foliage.
  Play a copy of the level in the viewport or fullscreen.
- Load levels from game code while worker jobs prepare assets. The engine
  activates the new scene after its GPU uploads finish.
- Package selected levels into a standalone Windows x64 game.

[Editor workflow](docs/editor.md) · [Scenes and assets](docs/scenes.md) · [Level transitions](docs/level-transitions.md)

## Rendering

| Area | Features |
|---|---|
| Geometry | Mesh culling, optional depth prepass and hierarchical depth occlusion, seven G-buffer targets, forward translucency |
| Materials | Deferred PBR, metallic-roughness and specular-glossiness inputs, normal and occlusion maps, emissive and unlit surfaces |
| Lighting | Environment lighting, directional cascades with PCF and PCSS, tiled point lights and cubemap shadows |
| Visibility | Raster and compute SSAO, XeGTAO, traced diffuse sky lighting |
| Indirect light | SSGI and SSR, traced diffuse and specular lighting, hybrid tracing and NRD denoising |
| Ray tracing | [Auto](docs/rendering.md#ray-tracing-backend-selection) selects inline DXR when available and falls back to Radeon Rays at startup |
| Image processing | Motion vectors, TAA, FXAA, histogram auto exposure with temporal adaptation and tone mapping |
| Inspection | Render Graph, render target inspection, CPU and GPU timings, Tracy profiling, PIX and RenderDoc capture |

[Follow a frame](docs/rendering.md) · [Inspect the G-buffer](docs/rendering.md#g-buffer-contract) · [Ray tracing dependencies](docs/build.md#optional-ray-tracing-and-denoising)

### A closer look

![Alpha blending and material close-up](docs/images/alpha-blending.png)

*Native render of alpha-blended materials with a caption appended.*

![PCF and PCSS directional shadow comparison](docs/images/shadow-filtering.png)

*Matched PCF and PCSS captures with native-resolution detail crops. A 5-degree light source setting makes the filtering difference visible.*

## Project status

The first stable release, v0.1.0, is in validation. APIs and asset formats can change.
See the [current state](docs/current-state.md) for available features, validation
results and known limitations. The [build guide](docs/build.md#build-verified-archives)
covers local preview archives for Editor and Showcase.

## Documentation

Start with the [documentation index](docs/README.md) for workflows, developer
guides and tests. The [project brief](agent/ProjectBrief.md) and
[roadmap](agent/Roadmap.md) describe the goals and planned work.

## Build

### Requirements

Use Windows x64 with Direct3D 12 feature level 12.0 and Shader Model 6.6
or higher. Install Visual Studio 2026 with Desktop development with C++,
MSVC v145, C++ CMake tools and the Windows SDK with DXC. You also need
CMake 4.2 or newer, Git and Git LFS.

### Get the sources

```powershell
git lfs install
git clone --recurse-submodules https://github.com/AlexGalkin8/BorealEngine.git
cd BorealEngine
git lfs pull
```

### Build the solution

In Developer PowerShell for Visual Studio 2026, build Showcase from the
repository root. The first build restores dependencies.

```powershell
msbuild samples/borealshowcase/BorealShowcase.slnx /restore /p:RestorePackagesConfig=true /m /p:Configuration=Release /p:Platform=x64
```

See the [build guide](docs/build.md) for the editor, Terrain, dependency
options and startup troubleshooting.

### Build a Deploy package

Build [BorealShowcase.slnx](samples/borealshowcase/BorealShowcase.slnx) in
**Deploy | x64** and run
`samples/borealshowcase/build/bin/x64/Deploy/BorealShowcase.exe`.
The standard package starts in `motion_vectors`. Press **F6** to load
`test_pbr_material`. See [packaging](docs/build.md#build-a-deploy-package)
to choose other levels and copy a complete build.

## Run the editor

Open [BorealEngine.slnx](engine/BorealEngine.slnx), select **Editor** in
**Debug | x64** or **Release | x64** and press **F5**. Choose **Boreal Showcase**
or create a project. Follow the [editor guide](docs/editor.md) to author,
play and package levels.

## Run the sample in Debug or Release

Open [BorealShowcase.slnx](samples/borealshowcase/BorealShowcase.slnx) and
press **F5** with **BorealShowcase** selected. For a direct Release launch,
start in the repository root.

```powershell
Set-Location .\samples\borealshowcase
.\build\bin\x64\Release\BorealShowcase.exe
```

Showcase opens [Intel Sponza](samples/borealshowcase/README.md#intel-sponza)
at 1280 × 720. Its assets require Git LFS. For terrain editing and
deformation, run the separate [BorealTerrain sample](samples/borealterrain/README.md).

### Controls

Hold the right mouse button to look around and use **WASD** to move.
Press **F6** for levels and **F1** for the debug menu. See
[Showcase controls](docs/running-showcase.md#controls).

## Change levels from game code

Use the [level transition API](docs/level-transitions.md#game-api) to request
a level, reset the current one and check the result.

## Architecture

| Module | Responsibility |
|---|---|
| [core](engine/include/engine/core/) | Common types, CPU asset import and worker jobs |
| [math](engine/include/engine/math/) | Vectors, matrices and coordinate conventions |
| [geometry](engine/include/engine/geometry/) | Geometry algorithms and bounding volume hierarchies |
| [platform](engine/include/engine/platform/) | Windows windowing and input |
| [scene](engine/include/engine/scene/) | Scene objects, cameras, terrain and CPU model resources |
| [render](engine/include/engine/render/) | Deferred renderer, GPU interfaces and Direct3D 12 backend |
| [engine](engine/include/engine/engine.h) | Application lifecycle, scene loading and frame loop |

Read [Rendering a frame](docs/rendering.md) for pass order and
[GPU resources and descriptors](docs/gpu-resources.md) for ownership and
synchronization.

## Repository structure

| Directory | Contents |
|---|---|
| [docs/](docs/README.md) | User guides, developer references and screenshots |
| [editor/](editor/) | Project browser, level editor and packaging UI |
| [engine/](engine/) | Public headers, implementation, shaders, dependencies and tests |
| [samples/](samples/) | Showcase and Terrain game solutions, settings and assets |
| [scripts/](scripts/) | Build and asset setup scripts |
| [agent/](agent/README.md) | Goals, decisions, task records and devlog |

## License

The original Boreal Engine code and shaders use the [MIT License](LICENSE).
This includes the Editor, sample application code and build scripts.
Third-party code and shader adaptations keep their respective licenses.
The MIT grant does not cover scene data, models, textures, fonts, logos or other media.
See the [Editor notices](editor/third-party-notices.md) and
[Showcase notices](samples/borealshowcase/deploy/third-party-notices.md) for bundled components.

## Contact

[Aleksandr Galkin](https://github.com/AlexGalkin8) · [X](https://x.com/alexandgalkin)
