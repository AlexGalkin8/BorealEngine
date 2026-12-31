# Windows distribution checks

[Release checklist](083-engine-release.md) · [Archive instructions](../../docs/build.md#build-verified-archives) · [Format checks](../../docs/file-formats.md)

These checks cover a local 0.1.0-dev build 389 over `102218c68b18` with working-tree
changes on 31 December 2026. A preview has no immutable source identity for uncommitted
edits. Rebuild, export fixtures and regenerate hashes on the approved release revision.

## Builds and files

- The x64 engine, Showcase and Terrain solutions built in Debug, Release and Deploy.
  Editor ships in the Release archive and builds in Debug and Release. The engine clean
  builds and the latest application solution builds completed without warnings.
  A concurrent test build temporarily locked an engine library. Repeating the build
  after the test linker finished succeeded.
- Created a C++ game with the checkout Editor's New Project workflow. Built the generated
  solution in all three configurations at a path containing a space. The standalone
  Editor also supports [scene-only projects](#archives) without a toolchain.
- Compared all 1,073 staged native files (883.08 MiB) in each of Debug and Release
  against the Showcase source data. Both copies matched, including the original sky.
- Two earlier clean Deploy attempts exhausted the disk while writing static libraries.
  The repeat on 31 December started with 6,998 MiB free and uncompressed output
  directories for the render and engine libraries. The clean Deploy engine rebuild,
  Showcase and Terrain all finished in one run. Showcase reloaded two scenes from 110
  packaged entries. Terrain reloaded one scene from 11 entries. These are local counts,
  not a disk-space requirement for a fresh checkout.
- The binary and mixed-input Deploy checks passed, including package verification and
  failed publication recovery. The Editor binary-level test and material, mesh and texture
  checks passed. The texture path read back nine BC mip levels from D3D12.
  The [packaged texture test](../../docs/cooked-assets.md) compared all 121 mips of the 13
  material textures with their loose products row by row. Both a plain and an encrypted
  test package passed D3D12 readback. The HDR environment passed a separate CPU check.
- The file format check exported a dev fixture and verified an independent copy including
  a path with spaces and Cyrillic characters. Wrong writer data, a truncated scene,
  a missing input file, a changed startup level and reuse of the output path were rejected.
  The original hashes stayed unchanged. Generate the frozen fixture only from the approved
  final writer.

## Debug startup and input

- Staged a private project containing `test_pbr_material` and `motion_vectors` outside
  the checkout. The Debug executables used Auto on the RTX with the D3D12 debug layer.
  Both selected DXR. In Showcase, D moved the camera and F6 opened the level chooser.
  Selecting the motion test changed the rendered frame from the PBR chart to the moving
  cubes. The log reported 7,210 triangles and 34 instances in the first level, then 36
  triangles and three instances in the second. Closing the window completed PSO and shader
  cache reporting.
- Editor opened the project through the file picker. Selecting the platform in the viewport
  updated the Outliner and the two mesh renderer rows in Details. Play hid the selection
  overlay. Esc returned to the editor with the selection, gizmo and grid intact. The Debug
  logs showed no errors or warnings. The original layout and recent project list matched
  their initial bytes after the check.
- These are windowed functional checks. The [fullscreen presentation results](../research/software-tracing-budget/release-pacing.md)
  include scripted motion and a [regular Release run with keyboard input](../research/software-tracing-budget/release-pacing.md#fullscreen-with-keyboard-input).

## Archives

The stock builds produced two independent ZIP files. The Editor contained 235 entries
including 152 engine shaders and includes. The Showcase contained 71 entries. Texture Cooker
read 110 entries from the packaged data and loaded both selected scenes. A repeated Windows
PowerShell run produced the same hashes. PowerShell 7 produced the same uncompressed paths
in the same order and the same bytes after extraction. The ZIP encodings differed. Use the checksum list from the delivered archive run.
Packaging rejected an existing output directory without changing it and refused the final
switch on the dev version. The standalone check refused an encrypted test archive even
when the parent process had the matching key. It preserved the parent environment.

Checked the native files in these ZIPs against the staged hashes and inspected their
PE imports, delayed imports and exports with MSVC DUMPBIN. All seven files in Editor
and six in Showcase were x64. Both apps imported 17 Assimp functions and Editor also
imported two PIX functions. Their packaged DLLs exported every requested name. The
seven NRD and 14 Radeon Rays names used by the loaders, including optional entry
points, were present. Both DXC and DXIL exposed `DxcCreateInstance`. The remaining
direct dependencies were Windows libraries, UCRT API sets and the release VC++ v14
runtime. This check covers the local archives. A clean Windows installation without
the development tools is still useful for testing driver and runtime prerequisites.

The runtime comparison used MSBuild's evaluated projects for both applications. All 19
Radeon Rays kernels in each installation matched the SDK. Independent negative controls
rejected mismatched reference bytes for two kernels, four runtime DLLs and the NRD notice.
The release comparison reread all 110 products against the expected
[environment override](#environment-provenance) and its selected binary dependencies.
[Negative checks](../../engine/tests/asset/check_binary_deploy.ps1) rejected one changed byte
in a same-size texture, a changed path and an extra product. The previously published test
package and configuration remained byte-identical. Additional tests exercised both
Windows PowerShell and PowerShell 7 with an invalid recipe, wrong scene and environment
IDs, and a missing replacement texture. A separate encrypted test with the same override
matched the loose products on CPU and GPU. Standalone packaging rejected it without a key.

These were ordinary extractions into a fresh directory outside the checkout. The tests used
a separate shader cache and a disposable copy of a native project.

- The packaged Showcase loaded `motion_vectors`. The level menu switched to `test_pbr_material`.
  The second scene displayed the material samples. After the last clean rebuild, both
  explicit backends completed this switch from the new archive. The software run loaded
  local NRD and Radeon Rays DLLs. The DXR run loaded NRD without the Radeon Rays DLL. Deploy strips the verbose backend log.
  This launch establishes startup and rendering. Hit parity uses the explicit
  [query test](096-dxr-backend.md).
- The extracted Editor opened a project at a path containing spaces, compiled the shaders,
  displayed the viewport and saved a change to the sun disk setting. On reopen the change
  persisted. The strict DXR run logged 34 instances and 7,210 triangles.
  Creating and building a new C++ game requires the matching sources and toolchain.
- The final preview extraction used a fresh shader cache. Auto chose DXR. The Editor
  compiled 133 shaders, opened the staged PBR scene and scanned 107 products with no issues.
  In Tools → Asset Browser, opening the mesh, material, texture and HDR folders displayed
  previews. These included the mapped ground material, paired faces, the leaf texture and
  the environment. The project had 52 meshes, 40 materials, 14 textures and one scene.
  No authoring files were present. The startup and shutdown log had no warnings or errors.
  The original layout and recent list matched their pre-test hashes after cleanup.
- After switching the packaged environment, the extracted Showcase switched from the
  motion scene to the chart with the studio lighting in both Auto and forced software.
  The software process loaded its local NRD and Radeon Rays DLLs. Auto loaded only NRD
  of those two libraries. The last packaging pass updated the credits and added documentation and license
  files. A byte comparison found identical executables, configuration, libraries,
  shaders and content.
- In the extracted Editor, New Project created a scene project with a Cyrillic name and a
  space. The empty level opened, Play entered the runtime and Esc returned to the grid.
  Recent Projects reopened the scene after restart. The first launch compiled 97 shaders,
  the second loaded all 97 from disk. No application warnings or errors were logged.
  Restored the original layout and recent list and compared them against the saved bytes.

## Backend selection and quality checks

- The [startup script](../../engine/tests/render/check_tracing_startup.ps1) passed 11 cases in
  each of Debug (Windows PowerShell 5.1) and Release (PowerShell 7). The unset default
  selected DXR on the RTX. Explicit DXR and software each rendered 38 frames.
  With each of three damaged shader copies, Auto rendered 38 frames on Radeon Rays and
  strict DXR stopped before the first frame with the expected stage. The invalid option
  was rejected. Restoring the shaders returned Auto to DXR.
- On Intel Iris Xe, the default selected software and completed 38 frames.
  The [query checks](../../engine/tests/render/dxrquerycheck.cpp) on the RTX agreed for
  all 1,024 strict rays. Exactly at the far endpoint software hit and DXR missed.
- With backend selection unset in Release, the Sponza → Village → many_lights → Sponza
  route passed 12 readbacks. History was invalid on the first frame of each scene
  and valid on the next two. The graph reported no errors.
- The 16-frame route from the PBR chart to many_lights and back checked live Low
  480 × 270, High 1920 × 1080 and Medium 960 × 540. A 961 × 541 viewport used 241 × 136
  and 481 × 271 grids. The route returned to Medium at 1080p with both histories active.
  With GPU-based validation, local DXGI peaks were 1,858.13 MiB on Auto, 1,905.86 MiB on
  software and 1,857.07 MiB on strict DXR. The validation layer adds overhead.
  The [fullscreen measurements](../research/software-tracing-budget/release-pacing.md)
  report displayed intervals separately from these correctness checks. The [live Medium run](../research/software-tracing-budget/release-pacing.md#auto-and-the-medium-button)
  selected DXR through Auto and saved Medium for all eight categories in an isolated layout.

## Environment provenance

The owner confirmed that `hdri/ue_test_pbr_atmosphere.btex` comes from an Unreal Engine
export. The 29 November capture used Sky Atmosphere in a copy of the test level. The
conversion replaced three solar disk texels with neighboring sky to avoid counting the
separate sun twice. The HDR introduced in `6431a87` is byte-identical to the authoring
source (SHA-256 `5d27bb6a196451807f886ebe85c1a12cd0cb2a8540e685216a9f9ac7a5a211b1`).
Both files identify `22a55887-f69f-4ef0-8dab-a29787c4a95d` via the HDR sidecar and
the product header. A CPU check decoded each to 512 × 256 RGBA and matched all 524,288
float components bit for bit. The same check passed for the procedural `material_studio`
environment.

Only the stock two-level Deploy selection uses the
[recipe](../../samples/borealshowcase/deploy/environment.json). The cooker replaces the
sky in a temporary scene document before resolving the dependencies. An independent
reader of the ZIP and its package matched 109 of 110 entries to the native files byte
for byte. The remaining entry was the PBR scene. The only difference in its 34,660
decoded bytes was the environment GUID. The only HDR product in the package was
Boreal's procedural material studio, ID `69a2d719-d477-40b7-9989-5d3b703b25a1`.
The original UE environment and the reference levels remain in the checkout.

## Notices and source identity

- The owner selected [MIT](../../LICENSE) for original code and shaders. Both archives
  include it alongside [Editor](../../editor/third-party-notices.md) and
  [Showcase](../../samples/borealshowcase/deploy/third-party-notices.md) credits.
  Third-party files and media are outside the scope of Boreal's MIT grant.
- Checked the local Assimp build inputs, NRD link targets and runtime includes for
  bundled components. Both ZIPs have notices for MathLib, ShaderMakeBlob, fmt,
  RmlUi containers and Assimp dependencies. The Editor also carries notices for
  the two queue implementations used by Tracy. The three embedded ImGui stb
  license blocks matched the existing stb image notice. Both archives include
  [instructions and rendering credits](../../docs/windows-packages.md).
- The [ft-lab model](https://ft-lab.github.io/gltf/pbr_material/gltfTest_PBRMaterial.glb)
  matched the first import in `33b0a7c` (SHA-256
  `2b088cbe584694ffe0a6554fc4c838c5934e4476ce44b0e1fdcbd0b9f59da795`).
  The [author's page](https://ft-lab.github.io/gltf.html) lists CC BY 4.0, while
  the file metadata declares CC0. The archive credits the author and describes
  changes to texture addressing, colors, alpha and conversion. The GLB binary
  payload matched across the material edits. The motion level uses a unit cube
  introduced in `3f53804`.

## Before distribution

- Review [NRD 4.18.0 terms](https://github.com/NVIDIA-RTX/NRD/blob/v4.18.0/LICENSE.txt).
  Check section 2 on redistribution and the supplement, sections 6.1(c) and 6.2(c),
  on attribution and trademark review. No evidence of written approval for marks
  was found in the repository. The local build includes a textual SDK credit.
- Review final credits, asset and dependency terms for the actual distribution.
  The stock binary archive excludes the UE environment. A source distribution
  would also include reference assets unless separately scoped.
- Repeat on the selected release revision and target device. Verify actual input and
  presentation, the full scene route, cold startup and checksums from a fresh extraction.
  Verify both readers against the final project and scene fixtures.
