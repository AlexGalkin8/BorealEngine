# 037 — Add the Deploy configuration to Visual Studio

- Date: 2026-12-01
- Status: implemented. Local verification passed. A separate-machine check remains open.
- Related roadmap milestone: M6. Integrated demo

For the [current Deploy build](../../docs/build.md#build-a-deploy-package),
select `Deploy | x64` in [BorealShowcase.slnx](../../samples/borealshowcase/BorealShowcase.slnx).
The default package in `samples/borealshowcase/build/bin/x64/Deploy/` starts
in `motion_vectors` and includes `test_pbr_material` in the F6 menu.
The solution paths and commands below describe the original verification.

## Outcome and scope

Add a selectable `Deploy | x64` configuration to
`engine/BorealEngine.slnx`. Use Release compiler and linker settings as
the starting point. Build and stage the runnable sample through Visual
Studio's normal Build Solution command.

## Plan

1. Add the solution configuration and map each participating project to
   `Deploy | x64` or to a compatible `Release | x64` configuration where
   project-specific deployment settings are unnecessary. Give Deploy outputs
   and intermediates their own paths wherever Deploy builds the project.
2. Resolve Deploy shader and data paths from the sample output directory
   so the build can run from any working directory. Stage the
   runtime HLSL sources and includes, settings and the assets needed by the
   included scenes. Check that the runtime accepts the alternate packaged scene through its settings file.
3. Audit the Release executable and its dependencies. Include redistributable
   runtime files required by the selected configuration, including DXC
   and Assimp where applicable. Document any system
   prerequisites, including the MSVC runtime if required. Check asset and
   dependency redistribution terms and include the required notices.
4. Document how to select Deploy in Visual Studio and find its output.

## Acceptance criteria

- `Deploy | x64` is selectable in Visual Studio and Build Solution produces
  the staged output. The same configuration builds via MSBuild with
  `/p:Configuration=Deploy /p:Platform=x64`. Missing inputs fail clearly.
- Debug and Release x64 still build with their existing paths and settings.
- The staged sample starts from a directory with spaces on a compatible
  Windows machine without the checkout or development tools. It also starts
  when launched from a different working directory.
- The default scene and one other packaged scene render correctly. Verify
  asset loading, runtime shader compilation, resize and clean shutdown.

## Implementation

Deploy builds its own objects and libraries, reuses the Release Assimp
dependency, and stages the sample under
`samples/BorealSample1/build/bin/x64/Deploy/`. MSVC uses `/O2`, `/GL`, and
`/LTCG`, with dead-code elimination and identical COMDAT folding. DXC uses
`-O3` at runtime. The build omits developer UI, capture backends, PIX event
instrumentation, debug-layer code, profiling, and debug symbols in the
package. It retains startup and runtime error reporting.

The package includes `test_pbr_material` and `motion_vectors`, data files,
HLSL, the Assimp and DXC runtimes, and third-party notices. Runtime paths
resolve relative to the executable. Use `--settings data/motion_vectors_settings.json`
to launch the second scene.

## Verification

- Baseline revision `e94a162` plus the Deploy changes.
- Build command: `msbuild engine/BorealEngine.slnx /m:1 /p:Configuration=Deploy /p:Platform=x64`.
- Debug and Release x64 also built through the solution.
- Local environment: Windows x64 build 26300.9974, MSVC v145, Direct3D 12,
  NVIDIA GeForce RTX 3070 Ti Laptop GPU.
- Both packaged scenes launched from a copied directory with spaces and an
  unrelated working directory. Both processes accepted a window resize
  and exited cleanly. A separate GPU readback linked against the Deploy
  engine confirmed both scenes render from the isolated package.
- The executable rejects capture arguments and reports missing settings.
  The package and import table contain no PIX, RenderDoc, or debug-layer
  dependencies. No PDB or developer UI shaders are staged.
- Validation on a separate machine without Visual Studio remains pending.

## Cooked material textures

The Deploy build runs the CPU-only BorealTextureCooker over the staged levels.
It uses the runtime scene importer and texture format policy to write BC mip
chains under `data/cooked-textures`. Source models are staged alongside them.
The game reads the packaged chains and falls back to RGBA8 if a chain is missing.
Debug and Release continue to use the writable local texture cache.

Local verification covered the default Showcase Deploy build, a single selected
Showcase level, a two-level Showcase package, and terrain materials. A Deploy
render probe loaded 72 packaged BC textures in Intel Sponza and 11 in
`test_pbr_material` from a package in a path with spaces. Both rendered six
frames from a different working directory with an empty local cache. The
packaged mip chains and source model were unchanged after the run.
