# Build and package BorealEngine

Run the commands below from the repository root in **Developer PowerShell for
Visual Studio 2026**. The editor, Showcase and Terrain have separate solutions
and share engine build outputs. Build one solution at a time.

## Prerequisites

- Windows x64, a Direct3D 12 device with feature level 12.0 or higher, and a
  driver that supports Shader Model 6.6.
- Visual Studio 2026 with **Desktop development with C++**, MSVC v145,
  **C++ CMake tools for Windows** (including Ninja), and a Windows SDK with
  `dxcapi.h`, `dxcompiler.dll` and `dxil.dll`.
- CMake 4.2 or newer on `PATH` for the Visual Studio 18 2026 generator.
- Git, Git LFS and access to the dependency downloads on the first build.
  MSBuild uses Windows PowerShell to prepare Radeon Rays.

## Get the sources

```powershell
git lfs install
git clone --recurse-submodules https://github.com/AlexGalkin8/BorealEngine.git
cd BorealEngine
```

For an existing checkout, initialize both importer submodules and fetch the
large scene files. Intel Sponza is the development startup level for Showcase.
Its buffers, textures and HDR environment must contain the actual assets.

```powershell
git submodule update --init --recursive
git lfs pull
```

See [Intel Sponza](../samples/borealshowcase/README.md#intel-sponza) to fetch
only this level. Restoring the original archive still requires the sky-only
HDR file from Git LFS.

## Build the solution

Select **Debug | x64** or **Release | x64** in Visual Studio and restore
NuGet packages. The following commands build the three applications in
Release. Substitute `Debug` for a development build with debug validation.

```powershell
msbuild engine/BorealEngine.slnx /restore /p:RestorePackagesConfig=true /m /p:Configuration=Release /p:Platform=x64
msbuild samples/borealshowcase/BorealShowcase.slnx /restore /p:RestorePackagesConfig=true /m /p:Configuration=Release /p:Platform=x64
msbuild samples/borealterrain/BorealTerrain.slnx /restore /p:RestorePackagesConfig=true /m /p:Configuration=Release /p:Platform=x64
```

| Application | Release executable | What to open |
|---|---|---|
| [Editor](editor.md) | `editor/build/bin/x64/Release/Editor.exe` | A `.borealproject` or a new project |
| [BorealShowcase](running-showcase.md) | `samples/borealshowcase/build/bin/x64/Release/BorealShowcase.exe` | Intel Sponza, Village and material tests |
| [BorealTerrain](../samples/borealterrain/README.md) | `samples/borealterrain/build/bin/x64/Release/BorealTerrain.exe` | Terrain editing and runtime deformation |

For direct Debug or Release launches, use the sample project directory as
the working directory to access all its levels. The Visual Studio projects
set this automatically. The [scene guide](scenes.md) explains path resolution.

### Diagnostics by configuration

| Default | Debug | Release | Deploy |
|---|---|---|---|
| Engine profiling and automatic GPU resource names | On | On | Off |
| D3D12 debug layer in the application | On | Off | Off |
| Engine shaders | Runtime DXC, debug info | Runtime DXC, optimized with debug info | Optimized, embedded by ShaderMake |
| Manual shader reload and capture backends | Available | Available | Omitted |

Use `/p:BorealUseProfiling=false` and `/p:BorealUseDebugNames=false` independently
in Debug or Release. Pass the same properties to all projects that share
libraries. The first flag also disables job timeline names. The second skips
automatic resource names and their formatting arguments. Explicit command
list labels are still available for errors. These options leave development
shader debug information intact.

Tracy requires `/p:BorealUseTracy=true` and engine profiling. Only `core`
compiles its client. Deploy excludes all three options and keeps warnings
and errors from Radeon Rays when the SDK exposes `rrSetLogLevel`.
See [shader packaging](rendering.md#shadermake-build) for the runtime DXC fallback.

## Dependency setup

| Dependency | How the build obtains it |
|---|---|
| Assimp | The core project runs [build_assimp.ps1](../scripts/build_assimp.ps1) when the selected bundled install is incomplete. Deploy uses the Release libraries. Pass `/p:BorealUseAssimp=false` to select TinyGLTF for glTF/GLB import. |
| RmlUi and FreeType | The [RmlUi target](../engine/third_party/rmlui/rmlui.targets) builds the pinned libraries with CMake. Deploy uses their Release configuration. |
| WinPixEventRuntime | The development build uses the NuGet package under `engine/packages`. Use the restore flags above for a clean checkout. |

To prepare both Assimp configurations ahead of time, run
`.\scripts\build_assimp.ps1`. The script also accepts `-Configuration Debug`
or `-Configuration Release`.

### Optional ray tracing and denoising

On x64, MSBuild prepares both dependencies before compiling Render. The
scripts verify pinned downloads with SHA-256. The first build needs network
access unless the archives are already cached.

- [Radeon Rays 4.1](../engine/radeonrays.props) builds once in
  `engine/build/radeonrays`. MSBuild rebuilds it when a required file is missing
  or the integration scripts change. The [runtime target](../engine/applicationruntime.targets)
  copies the DLL, 19 HLSL kernels and both licenses next to each application,
  including Showcase Deploy.
  Use `/p:BorealRadeonRaysBuild=C:\path\to\cache` to supply an existing build
  with the same DLL and SDK directory layout. MSBuild validates this directory
  without modifying it. Use `/p:BorealUseRadeonRays=false` to skip preparation
  and copying. This leaves previously staged files in place.
  To prepare the cache manually, run
  `powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\engine\third_party\radeonrays\build.ps1 -BuildOnly`.
  Omitting `-BuildOnly` also stages the runtime into Showcase Release by default.
- [NRD 4.18.0](../engine/third_party/nrd/build.ps1) builds a Release DLL with
  embedded DXIL. Each application receives the DLL and license.
  A custom `BorealNrdRoot` must contain the headers, Release DLL and license.
  Use `/p:BorealUseNrd=false` to build without NRD.

## Build a Deploy package

Build the game's solution in **Deploy | x64**. The engine solution skips
the editor in this configuration. For the standard Showcase package, run

```powershell
msbuild samples/borealshowcase/BorealShowcase.slnx /m:1 /p:Configuration=Deploy /p:Platform=x64
```

Launch `samples/borealshowcase/build/bin/x64/Deploy/BorealShowcase.exe`.
The [Showcase project](../samples/borealshowcase/BorealShowcase.vcxproj)
stages [the motion preset](../samples/borealshowcase/config/motion_vectors_settings.json)
as `config/settings.json`. It starts in `motion_vectors`. Press **F6** to
switch to `test_pbr_material`. This package omits the large Sponza dataset.

### Upgrading a staged shader directory

On the first build over the legacy flat shader layout, MSBuild moves known
old engine shader paths into a unique folder under the project's intermediate
directory (`legacy-shaders/`). The same migration runs for games that stage
development shaders. Files at other paths are left in place. Review the backup
before cleaning intermediate files if you edited a staged shader locally.

### Select levels

These examples use levels included in the repository. The first builds
one level. The second packages both rooms with the sphere scene selected
at startup. Quote the pipe-separated argument in PowerShell.

```powershell
msbuild samples/borealshowcase/BorealShowcase.slnx /m:1 /p:Configuration=Deploy /p:Platform=x64 /p:BorealDeployScene=motion_vectors
msbuild samples/borealshowcase/BorealShowcase.slnx /m:1 /p:Configuration=Deploy /p:Platform=x64 /p:BorealDeployScene=cornell_box_spheres '/p:BorealDeployLevels=motion_vectors|cornell_box_spheres'
```

The output directories under the game's `build/bin/x64/` are
`Deploy-motion_vectors/` and `DeployProject/`, respectively. Include the startup
level in the selection. With no overrides, generated games package their
configured startup level. The editor offers the same [packaging workflow](editor.md).

The [staging script](../engine/deploy/stage_scene.ps1) validates the selected
levels and invokes the [asset cooker](../engine/deploy/texturecooker.cpp).
For each .bscene, Deploy resolves the [binary products](cooked-assets.md#cook-and-load-a-scene)
by ID and copies their original bytes, including LODs embedded in the mesh.
The stock Showcase Deploy selection applies an [environment override](cooked-assets.md#deploy-archives)
to the staged `test_pbr_material.bscene`. It uses Boreal's procedural `material_studio.btex`.
Debug, Release, Editor and custom level selections keep the project's environment.
This path does not import models, recompress textures or
regenerate LODs. Source assets and sidecars are optional. Settings and
input remain JSON in the config directory beside data. Legacy GUID-based JSON scenes still use the cooker.
Fully cooked selections publish [content.pak](cooked-assets.md#deploy-archives)
and a .pak-required marker. The cooker reads all blocks and reloads each
scene from that archive before replacing the previous selection. Path-based
levels or missing GUIDs select legacy loose staging with a warning for the
affected levels. A failed cook stops the build.

Set /p:BorealEncryptPak=true for encrypted Deploy builds. Supply the key
through BOREAL_PAK_KEY_FILE at build and launch. Encryption rejects a mixed
legacy selection.

Deploy publishes the marked data and config directories together. If publishing
config fails, staging restores the previous data directory. Rebuilding
with fewer levels removes stale products. Existing unmarked multi-level output
is protected. For older single-level and default Showcase packages with recognizable
settings and a startup scene, the first migration preserves the previous data
under the project's intermediate `legacy-data/` directory. Review this backup
before cleaning intermediates. Run `engine/tests/asset/check_deploy.ps1` after
building Showcase Deploy to test publication, failure recovery and mixed formats.

Selected-level staging accepts GLB, glTF and OBJ. Referenced buffers, images
and material libraries must stay within the model directory. Convert FBX
assets to a supported package format first. Terrain materials and cover use
glTF/GLB assets under the data root. Foliage also accepts OBJ.

Copy the entire output directory, including `config`, `data`, DLLs, any
staged shaders, runtime kernels and licenses. The destination needs the
[Visual C++ v14 x64 Redistributable](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist/)
and the graphics capabilities listed above. Deploy resolves relative
settings and data paths from the executable directory. It omits the editor,
debug UI, profiler and capture backends.

### Build verified archives

The Editor archive supports [creating and opening scene projects](editor.md#open-a-project)
on a machine without the source tree. Game compilation requires an engine checkout.

For a local Windows preview, build Editor in Release and both the default Showcase
and Texture Cooker in Deploy from the same full checkout. The stock Showcase build
runs the cooker automatically. Use a new destination directory.

```powershell
powershell.exe -NoProfile -File scripts/package_release.ps1 -Destination engine/build/release/preview
```

[The packaging script](../scripts/package_release.ps1) checks the build number,
revision, product version and configuration in all three executables. It checks
the staged configuration, Editor templates and blank scene, fonts and Showcase UI
against the stock files. MSBuild evaluates both application projects with the installed
C++ toolchain to locate the matching DLLs, Radeon Rays kernels and runtime notices.
The ten shared notices staged with Showcase must match the corresponding dependency,
shader and Windows SDK files. Editor takes its SDK notices from its own selected SDK.
The archive also contains licenses taken directly from the pinned SDK dependencies
and importer sources. Use the same SDK selection and dependency roots as the build.
Texture Cooker uses
`--verify-package-products` to resolve both levels with the stock environment recipe.
It checks all paths, compares the adapted scene's ID, schema and entire decoded document
and requires byte-for-byte matches for the remaining products. It then loads both levels.
The environment check runs before deployment replaces the previous package and again
before archiving. It rejects extra entries and stale products that still have valid GUIDs.
The standalone Showcase must also pass this check without an external package key.
Validate an encrypted game with its own key provider separately.
The script writes one Editor ZIP, one Showcase ZIP
and `SHA256SUMS.txt`. The Editor shader list comes from [BorealEngine.slnx](../engine/BorealEngine.slnx).
Add new HLSL sources and includes there before packaging. The check rejects missing
tracked shaders and excludes undeclared local files. Each ZIP entry
is read back and checked against its input. Distribute a directory only after
the script exits successfully and the checksum list is present.

- Extract each ZIP into its own empty directory outside the checkout. Verify
  `Editor.exe` opens a project and renders a viewport. The Editor includes
  editable HLSL, project templates and a blank level. Building a new game
  also needs the matching source checkout and the tools listed above.
- Launch `BorealShowcase.exe` from the extracted Showcase directory. Verify
  `motion_vectors`, then switch to `test_pbr_material`. Game assets live in
  `data/content.pak`. Engine DXIL is embedded by ShaderMake. Radeon Rays
  requires the separate `radeonrays-kernels/` files at run time.
- Both archives include [getting started instructions](windows-packages.md) as `README.md`,
  the [MIT License](../LICENSE) for original code and shaders and separate dependency
  notices, including the libraries compiled into the default runtime dependencies. Neither archive includes debug
  symbols, capture tools, saved layouts or local benchmark data.

For a final archive, rebuild from a clean checkout of the exact approved revision
with an empty prerelease field in [version.json](../engine/version.json), then add
`-Release`. The script rejects a dirty tree, a shallow checkout and stale executable
version information. Local edits do not change the embedded Git revision. Use a
fresh build for any changed source, including for a preview. Packaging creates no
Git tag or remote release.

## Diagnose startup

- **Missing DXC or shader source.** The [runtime targets](../engine/applicationruntime.targets)
  copy the x64 SDK compiler and validator. The [shader compiler](../engine/source/render/source/interface/d3d12/d3d12shadercompiler.cpp)
  looks for `shaders/` beside the executable first. In development builds,
  if that directory is absent, it searches parent directories for `engine/shaders`.
  The default Deploy build embeds the engine permutations. Rebuild Deploy
  after changing a shader. A game with project shaders still uses DXC for those
  files. Setting `BorealUseShaderMake=false` also stages the engine sources for DXC.
- **Wrong scene or missing model.** Check the working directory, the selected
  settings file and the level assets. After an LFS pull, rebuild if you
  launch from a staged output directory.
- **Missing software GI or denoising options.** Verify optional dependencies
  in the application's actual output directory. Check the active passes and
  their inputs using the [rendering guide](rendering.md).
