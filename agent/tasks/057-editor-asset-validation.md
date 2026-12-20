# 057 — Project asset import, missing references and Deploy checks

Status: planned. Priority: P0. Stage: E3.

## Starting point

An external model can retain an absolute path. A missing model can stop the
[scene loader](../../engine/source/scene/source/sceneloader.cpp) before the editor
opens the level. [Deploy staging](../../engine/deploy/stage_scene.ps1) supports
GLB, glTF and OBJ. The editor also opens FBX.

## Steps

1. Resolve a level's asset references before loading. List owning levels, models,
   missing files and external links. Include local buffers, textures, OBJ material
   libraries, environment, terrain layers and foliage. Respect each path's base.
2. Offer Import into Project. Preview the copy set and destination conflicts.
   Preserve relative dependencies, reject unsafe paths and keep original files
   intact. Update project references only after validating the copied assets.
3. Offer Locate and Relink before opening a broken level, including the startup
   level. Validate candidate replacements before committing repairs. Preserve
   the current level and files on cancellation or failure.
4. Run a read-only check for the selected levels before packaging. Share staging
   rules or test parity with them. Distinguish portability warnings from errors
   such as unsupported FBX, missing dependencies or invalid resource paths.

## Acceptance criteria

- Import glTF with an external buffer and image, GLB with embedded data and OBJ
  with MTL and textures. Move a test project and verify all managed assets reload.
- Remove a model from a fixture, locate its replacement and reopen. A failed
  repair leaves the saved level unchanged. A conflicting import preserves both sources.
- Preflight reports the offending level and asset for FBX and missing textures.
  A repaired selection passes single-level and multi-level staging and launches.
