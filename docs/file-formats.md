# File formats and compatibility

The format number determines whether a reader understands a file.
`engine_version` identifies the writer for diagnostics. A newer engine can
write the same format. Changing [engine/version.json](../engine/version.json)
does not change the supported schemas.

## Authored files

| File | Current contract | Legacy and unsupported input |
| --- | --- | --- |
| [Project](../editor/source/projectdescriptor.cpp) | `BorealProject 1`, relative settings path, optional `engine_version <version>` on separate lines | Two lines are sufficient. Opening leaves the file unchanged. An invalid header, unknown version or missing settings file blocks project selection. |
| [Scene](../engine/include/engine/scene/sceneformat.h) | JSON object with integer `format_version` equal to 1. Optional `engine_version` must be a nonempty string. | Absence of both fields identifies the original payload. A writer without a format, an invalid version or an unsupported format fails validation. |

[SceneLoader](../engine/source/scene/source/sceneloader.cpp) checks the root
before importing assets. [Level storage](../editor/source/levelstorage.cpp)
checks the on-disk version again on save, stamps both fields and replaces
the file through a temporary file. Unknown root properties survive the save.
The editor rebuilds individual sections, so this is not a general merge of
concurrent edits. Opening a legacy file never triggers an automatic rewrite.

[Deploy staging](../engine/deploy/stage_scene.ps1) checks scene metadata
before rewriting asset paths. It upgrades legacy copies in staging using the
cooker's product version. Standalone games and Deploy use settings directly,
so the editor project descriptor is not required. Keep the PowerShell check
in sync with the scene header when introducing a new schema.

## Inventory for v0.1.0

| Data | Representation and compatibility boundary |
| --- | --- |
| [Settings](../engine/source/engine/source/settings.cpp) and [input](../engine/source/platform/source/input.cpp) | Unversioned JSON. Settings select the startup scene and input configuration. A project version does not validate these files. |
| Models, lights, cameras and outliner | Scene sections covered by the root format. External assets retain their source formats. |
| Materials and foliage | Imported model materials use their source asset format. Terrain material and cover references, tiling, foliage asset and placement data belong to the scene. |
| [Terrain](../engine/include/engine/scene/terrain.h) | Independent nested `terrain.version`. Version 1 is flat, 2 adds sparse height samples and 3 adds coverage data. The editor selects the representation from the data. |
| [Terrain checkpoint](../samples/borealterrain/source/levelsave.cpp) | Binary `BBTS` version 1 stores terrain and camera state. This is player data. Preserve it on incompatibility. |
| [Mesh LODs](../engine/source/core/source/meshlod.cpp) | Derived `.lod` files in the v2 namespace. Counts, errors and indices are validated. |
| [Prepared textures](../engine/source/core/source/texturepreparation.cpp) | Derived BC mip data keyed by `bc-directxtex-v1` with size checks. Repackage cooked assets when changing the cache contract. |
| [DXIL](../engine/source/render/source/interface/d3d12/d3d12shadercache.cpp) and [PSOs](../engine/source/render/source/interface/d3d12/d3d12pipelinecache.cpp) | Runtime caches use `BorealDXIL01` and `BORLPSO1` signatures and checksums. PSO reuse also depends on the adapter. [ShaderMake](../engine/tools/shadermake/main.cpp) produces build artifacts separately. |
| [Debug layout](../engine/source/engine/source/debug/layout.cpp) and [recent projects](../editor/source/projectbrowser.cpp) | Local ImGui settings and a text list of paths. Neither has an authored content schema. |

Before release, freeze representative fixtures, test checkpoint compatibility
and invalidate each derived cache independently. Verify recovery from stale
data in development and startup with only packaged data in Deploy.

## Repeat the compatibility check

Build Editor in x64 Release with profiling enabled. From the repository root
in an x64 Visual Studio developer command prompt, use a fresh scratch folder.
Expected error logs exercise invalid scene versions. The test checks that
the rejected inputs survive unchanged.

```bat
set "PATH=%CD%\editor\build\bin\x64\Release;%PATH%"
set "CHECK=%CD%\engine\build\versioncheck"
if not exist "%CHECK%" mkdir "%CHECK%"
cl /nologo /std:c++20 /EHsc /MD /O1 /Gy /DNDEBUG /DUNICODE /D_UNICODE /DBOREAL_RELEASE /DBOREAL_PROFILING /DNOMINMAX ^
  /Iengine\include /Iengine\third_party\tinygltf\source editor\tests\fileformatcheck.cpp ^
  /Fo"%CHECK%\fileformatcheck.obj" /Fe"%CHECK%\fileformatcheck.exe" /link /LTCG ^
  editor\build\obj\x64\Release\levelstorage.obj editor\build\obj\x64\Release\projectdescriptor.obj ^
  engine\build\lib\engine\x64\Release\engine.lib engine\build\assimp\install\release\lib\assimp.lib ^
  user32.lib ole32.lib uuid.lib shell32.lib
"%CHECK%\fileformatcheck.exe" "%CHECK%\run-%RANDOM%"
```
