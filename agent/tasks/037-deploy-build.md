# 037 — Add the Deploy configuration to Visual Studio

- Date: 2026-12-01
- Status: planned
- Related roadmap milestone: M6. Integrated demo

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
   included scenes. Check that the scene selector only exposes packaged scenes.
3. Audit the Release executable and its dependencies. Include redistributable
   runtime files required by the selected configuration, including DXC,
   WinPixEventRuntime and Assimp where applicable. Document any system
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
- Record the revision, build command, output directory and contents, test
  environment and smoke-test results in this task.
