# 083 — Boreal Engine v0.1.0

Status: planned. Priority: P0 for M6. See the [roadmap](../Roadmap.md).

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

- Define the engine version once using semantic versioning, starting at 0.1.0.
  Generate the build number, Git revision and configuration at build time.
  Show consistent metadata in startup logs, Debug Menu, Editor and Windows
  version resources for engine-owned executables and DLLs.
- Inventory project, scene, material, terrain, foliage, mesh cache, texture cache
  and shader cache formats. Preserve existing version numbers. Start new schemas
  at 1 and identify legacy files explicitly. Track format revisions independently
  from engine releases. For binary files, define a header with magic, format
  version, engine version and flags where applicable.
- Establish v0.1.0 project and scene fixtures for future compatibility tests.
  Migrate supported older authored files without losing edits. Report unsupported
  newer versions without overwriting files. Rebuild incompatible derived caches.

## Release checks

- Test legacy import, save and reopen, unsupported versions and stale caches.
- Run clean x64 Debug, Release and Deploy builds for supported targets.
  Launch packaged Showcase without the source tree and verify Editor startup.
- Compare Intel Sponza, Village and Cornell Box at fixed settings. Record image
  differences, frame times, peak GPU memory and known limitations.
- Prepare CHANGELOG.md, verify dependencies and redistribution rights, and
  package Editor and Showcase separately. Verify artifact metadata against
  the release revision before tagging v0.1.0 and publishing a GitHub Release.
