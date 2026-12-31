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

## Asset metadata

The [asset module](../engine/include/engine/asset/assetmetadata.h) takes a
source path such as `models/tree.glb` and appends `.meta` to the full name.
Keep the two files together when moving or committing an asset.

```json
{
  "format_version": 1,
  "guid": "00112233-4455-4677-8899-aabbccddeeff",
  "type": "model",
  "import_settings": {}
}
```

`readAssetMetadata` is read-only. `getOrCreateAssetMetadata` requires an
existing source and a type (`model`, `texture`, `material` or `scene`).
It creates a missing sidecar with empty importer settings. Invalid metadata,
unknown versions and type mismatches return an error without replacing the
file. The [source GUID](../engine/include/engine/asset/assetid.h) is nonzero.
Sub-ID zero denotes the source. Named model products receive nonzero sub-IDs derived from their semantic names. See [project assets](assets.md) for source references, migration, dependency
tracking and packaging.

Run the [metadata check](../engine/tests/asset/assetmetadatacheck.cpp) after
building the Release asset library in an x64 developer command prompt.

```bat
cl /std:c++20 /EHsc /MD /Iengine\include engine\tests\asset\assetmetadatacheck.cpp ^
  /Foengine\build\assetcheck.obj /Feengine\build\assetcheck.exe /link /LTCG engine\build\lib\asset\x64\Release\asset.lib
engine\build\assetcheck.exe engine\build\asset-test-%RANDOM%
```

## Inventory for v0.1.0

| Data | Representation and compatibility boundary |
| --- | --- |
| [Settings](../engine/source/engine/source/settings.cpp) and [input](../engine/source/platform/source/input.cpp) | Unversioned JSON. Settings select the startup scene and input configuration. A project version does not validate these files. |
| Models, lights, cameras and outliner | Scene sections covered by the root format. External assets retain their source formats. |
| Materials and foliage | Imported model materials use their source asset format. Terrain material and cover references, tiling, foliage asset and placement data belong to the scene. |
| [Terrain](../engine/include/engine/scene/terrain.h) | Independent nested `terrain.version`. Version 1 is flat, 2 adds sparse height samples and 3 adds coverage data. The editor selects the representation from the data. |
| [Terrain checkpoint](../samples/borealterrain/source/levelsave.cpp) | Binary `BBTS` version 1 stores terrain and camera state. This is player data. Preserve it on incompatibility. |
| [Mesh LODs](cooked-assets.md#mesh-schema-2) | Mesh schema 2 embeds simplified index buffers and local errors. Schema 1 loads as LOD0 only. The v3 BDDC cache is local to source import. |
| [Prepared textures](../engine/source/core/source/texturepreparation.cpp) | Derived BC mip data keyed by `bc-directxtex-v2` with BDDC checks. Repackage cooked assets when changing the cache contract. |
| [DXIL](../engine/source/render/source/interface/d3d12/d3d12shadercache.cpp) and [PSOs](../engine/source/render/source/interface/d3d12/d3d12pipelinecache.cpp) | Runtime caches use `BorealDXIL01` and `BORLPSO1` signatures and checksums. PSO reuse also depends on the adapter. [ShaderMake](../engine/tools/shadermake/main.cpp) produces build artifacts separately. |
| [Debug layout](../engine/source/engine/source/debug/layout.cpp) and [recent projects](../editor/source/projectbrowser.cpp) | Local ImGui settings and a text list of paths. Neither has an authored content schema. |

## Player checkpoints

BorealTerrain uses `%LOCALAPPDATA%\borealterrain\saves\level-<name>.sav`.
F9 validates the complete checkpoint before changing terrain or camera state.
F5 applies the same validation before replacing an existing regular file.
A different level name, camera type, terrain dimensions, unsupported version,
invalid pose, non-finite height, truncation or trailing data blocks replacement.
Move an incompatible file to a backup location before starting a new save.
F8 reloads the authored level independently of this file.

BBTS v1 remains little-endian. Seven 32-bit fields encode magic, version,
name length in bytes, chunks per axis, cells per chunk, float cell size and
camera type. The level name is followed by nine float camera components,
all float heights and all byte coverage values. There is no checksum in v1.
A byte change that still produces valid values can go undetected.

The [checkpoint check](../samples/borealterrain/tests/checkpointcheck.cpp)
constructs frozen v1 bytes independently of the writer for both map sizes.
It redirects LOCALAPPDATA for the test process only. The scene checks include
terrain versions 1 through 3 and refusal to overwrite newer nested versions.

## Check project settings without a GPU

The [startup settings test](../editor/tests/projectsettingscheck.cpp) opens a
temporary project with a UTF-8 path, changes its first level and reopens it
through the game settings loader. It checks escaping, sections, duplicate
options, malformed files, legacy flat settings and a locked destination.
It writes only inside a new scratch folder and never starts the editor or game.

With the Release core build information already generated, run from the
repository root in an x64 Visual Studio developer command prompt.

```bat
set "OUT=%CD%\engine\build\checks\project"
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /std:c++20 /utf-8 /EHsc /MD /Od /Gy /Gw /DNDEBUG /DUNICODE /D_UNICODE /DBOREAL_RELEASE /DNOMINMAX ^
  /Iengine\include /Iengine\include\engine\core /Iengine\third_party\tinygltf\source /Iengine\build\obj\core\x64\Release\generated ^
  /Fo"%OUT%\\" /Fe"%OUT%\projectcheck.exe" editor\tests\projectsettingscheck.cpp editor\source\projectdescriptor.cpp ^
  engine\source\engine\source\settings.cpp engine\source\core\source\utility.cpp engine\source\core\source\log.cpp ^
  engine\source\core\source\buildinfo.cpp user32.lib /link /INCREMENTAL:NO /OPT:REF
if not errorlevel 1 "%OUT%\projectcheck.exe" "%OUT%\project-%RANDOM%-%RANDOM%"
```

## Repeat the compatibility check

Build Editor in x64 Release with profiling enabled. From the repository root
in an x64 Visual Studio developer command prompt, use a fresh scratch folder.
Expected error logs exercise invalid scene versions and malformed model references. The test checks that
the rejected inputs survive unchanged.

```bat
set "PATH=%CD%\editor\build\bin\x64\Release;%PATH%"
set "CHECK=%CD%\engine\build\versioncheck"
if not exist "%CHECK%" mkdir "%CHECK%"
cl /nologo /std:c++20 /EHsc /MD /O1 /Gy /DNDEBUG /DUNICODE /D_UNICODE /DBOREAL_RELEASE /DBOREAL_PROFILING /DNOMINMAX ^
  /Iengine\include /Iengine\third_party\tinygltf\source editor\tests\fileformatcheck.cpp ^
  /Fo"%CHECK%\fileformatcheck.obj" /Fe"%CHECK%\fileformatcheck.exe" /link /LTCG ^
  editor\build\obj\x64\Release\assetfiles.obj editor\build\obj\x64\Release\projectgenerator.obj ^
  editor\build\obj\x64\Release\levelstorage.obj editor\build\obj\x64\Release\projectdescriptor.obj ^
  engine\build\lib\engine\x64\Release\engine.lib engine\build\assimp\install\release\lib\assimp.lib ^
  user32.lib ole32.lib uuid.lib shell32.lib
"%CHECK%\fileformatcheck.exe" "%CHECK%\run-%RANDOM%"
"%CHECK%\fileformatcheck.exe" "%CHECK%\create-%RANDOM%" --new-project editor\build\bin\x64\Release
```

The `--new-project` check accepts an Editor output directory or an extracted Editor ZIP
directory. It exercises both standalone and checkout templates in scratch folders,
including a Unicode name, saving and moving a project, incomplete templates, missing
input and an existing destination. It leaves the installation unchanged.

To prepare a portable compatibility fixture, pass the stock Editor config directory.
The test writes a new descriptor and a schema 3 binary scene through the Editor.
It checks that saving retains the scene ID, then reopens the project with exposure
−1.25 EV, directional lighting enabled and the solar disk disabled.

```bat
set "SOURCE=%CHECK%\writer-%RANDOM%-%RANDOM%"
"%CHECK%\fileformatcheck.exe" "%SOURCE%" --export editor\config
"%CHECK%\fileformatcheck.exe" "%CHECK%\reader-%RANDOM%-%RANDOM%" --verify "%SOURCE%\fixture"
```

Keep the entire `fixture` folder from the final release build. Pass its path to
`--verify` on a later build. The reader copies all four files to a fresh scratch
directory before opening the project. Its own version can differ from the writer.
Recreating the files with the new build only tests the new writer and reader together.
Each scratch directory must be unused.

Build BorealTerrain in the same configuration and continue in that prompt.

```bat
cl /nologo /std:c++20 /EHsc /MD /O1 /Gy /DNDEBUG /DUNICODE /D_UNICODE /DBOREAL_RELEASE /DBOREAL_PROFILING /DNOMINMAX ^
  /Iengine\include samples\borealterrain\tests\checkpointcheck.cpp ^
  /Fo"%CHECK%\checkpointcheck.obj" /Fe"%CHECK%\checkpointcheck.exe" /link /LTCG ^
  samples\borealterrain\build\obj\x64\Release\levelsave.obj d3d12.lib dxgi.lib dxguid.lib d3dcompiler.lib ^
  engine\build\lib\engine\x64\Release\engine.lib engine\build\assimp\install\release\lib\assimp.lib ^
  user32.lib ole32.lib uuid.lib shell32.lib
"%CHECK%\checkpointcheck.exe" "%CHECK%\checkpoint-%RANDOM%"
```
