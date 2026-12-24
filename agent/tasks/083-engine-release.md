# 083 — Boreal Engine v0.1.0

Status: in progress. Priority: P0 for M6. See the [roadmap](../Roadmap.md).

## Renderer prerequisites

1. Implement the transient resource pool. Respect GPU completion when reusing
   textures and buffers. Keep imported resources and persistent history separate.
2. Build the [incremental Render Graph](../TechnologyRoadmap.md#incremental-infrastructure-prototypes).
   Declare reads and writes, compile dependencies, track lifetimes and transitions,
   then execute passes in dependency order.
3. Move geometry, lighting, translucency and postprocessing into the graph.
   Compare fixed reference frames at each step. Exercise pass toggles, history,
   resize, debug views and scene transitions before retiring redundant paths.

## Engine logo

- The approved Khibiny [vector mark](../../media/boreal.svg) combines the northern lights,
  a mountain ridge and the North Star. The README uses light and dark wordmarks.
- Editor and Showcase embed the same [Windows icon](../../media/boreal.ico). Both x64
  Release executables passed resource checks at all ten sizes from 16 to 256 pixels.
- Checked the mark on light and dark backgrounds and in Debug Menu at 75%, 100%, 150%
  and 200% scale. The extracted Editor archive opened the project picker with its icon.
  Opening a project from the archive remains part of release validation.

## Versioning after renderer cleanup

- [Engine version](../../engine/version.json) is the single source for the release
  number. Use an empty prerelease string for a final release. Each numeric component
  fits in a 16-bit Windows version field.
- Include `<engine/core/utility/buildinfo.h>` and use `core::getEngineVersion().text`
  for the version label or `core::getBuildInfo()` for all fields. MSBuild runs
  [the generator](../../scripts/generate_buildinfo.ps1) before compiling core.
  Only `buildinfo.cpp` includes the generated header in the intermediate directory.
  The build number counts commits reachable from the recorded Git revision.
  Branches may share a count. Use the full revision to identify the commit.
  Uncommitted edits do not change either field. Shallow clones report zero for
  the count. Without Git metadata the revision is `unknown` and the count is zero.
- Editor, Showcase, Terrain and Texture Cooker import [version.props](../../engine/version.props).
  Import it in new engine-owned EXE or DLL projects that build after core.
  Keep the generated resource header next to the matching core library. The
  fourth numeric file version field saturates at 65535. The file version
  string, startup log and Tracy application info retain the full count.
  Third-party runtimes and user projects keep their own version resources.
- Debug Menu and Editor share the [About dialog](../../engine/source/engine/source/debug/about.cpp).
  Its copy action uses the same build description as the startup log and Tracy.
- [File inventory and compatibility](../../docs/file-formats.md) covers project
  and scene format 1, embedded terrain, checkpoints and derived data.
  [File format checks](../../editor/tests/fileformatcheck.cpp) cover legacy
  reads, save and reopen, and refusal to overwrite unsupported formats.
- The [BBTS check](../../samples/borealterrain/tests/checkpointcheck.cpp) verified byte-for-byte v1 saves
  for 64 m and 128 m levels and 28 rejected cases without overwriting data.
  Release checks also covered nested terrain versions 1–3, BC and LOD invalidation,
  shader cache dependency changes and D3D12 pipeline library recovery.
- Freeze v0.1.0 project and scene fixtures at release. Review binary headers
  for magic, format version, engine version and flags where applicable.
  Verify that stale derived caches rebuild and packaged assets remain usable.

## Release checks

- Test legacy import, save and reopen, unsupported versions and stale caches.
- Run clean x64 Debug, Release and Deploy builds for supported targets.
  Launch packaged Showcase without the source tree and verify Editor startup.
- Compare Intel Sponza, Village and Cornell Box at fixed settings. Record image
  differences, frame times, peak GPU memory and known limitations.
- Prepare CHANGELOG.md, verify dependencies and redistribution rights, and
  package Editor and Showcase separately. Verify artifact metadata against
  the release revision before tagging v0.1.0 and publishing a GitHub Release.
