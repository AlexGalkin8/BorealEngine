# Cooked asset formats

Use `.btex` for a 2D texture, `.bmesh` for an indexed triangle primitive and
`.bmat` for a material. A `.bscene` stores imported hierarchies and individual mesh placements.
All four share a versioned header and chunk directory.
Their schemas, readers and payloads are type-specific. Legacy texture products
with the `.basset` extension remain readable. New writes require the typed extension.

Keep the source and its GUID sidecar in Git. Publish the product under a **separate root**
such as `Library/Windows`. Registering the source and its product under a single
root produces a duplicate GUID. Recook after changing pixels or import settings.
The product is an explicit snapshot. It has no dependency on the original image,
a sidecar or a local texture cache at load time.

## Cook and read a texture

Build Showcase Deploy x64, then run from the repository root in PowerShell.

```powershell
$source = 'samples/borealshowcase/authoring/scenes/test_pbr_material/models/gltf-test-pbr-material/textures/check_1.png_8.png'
engine/build/bin/texturecooker/x64/Deploy/BorealTextureCooker.exe --texture $source engine/build/Library/Windows/checker.btex
```

The default output is a runtime product. Pass `--editor` to retain one extra
editor-only metadata chunk. It stores the asset name, source filename only,
importer name and version, import settings and a preview mip index. The
existing mip at most 256 pixels on the long axis serves as the preview.
There is no duplicated thumbnail payload. Both modes preserve the source GUID.
Keep the two variants in separate registry roots.

The cooker creates a missing source sidecar. This command only cooks one image.
Scene packaging selects texture views from material usage.

Scan the product root with `AssetRegistry::scan` in read-only mode. Pass the
original `AssetId` to `AssetManager::loadTexture`. Select the nonempty chain
(`srgb_mips` or `linear_mips`) and pass it with the matching color space to
`ResourceCache::getOrCreateTexture`. Submit the Direct list before using the
texture. Existing resource ownership and queue fences apply.

Use `inspectTextureAsset` for the directory and description only. Use
`readTextureMip` to fetch one level, for example a small preview. The returned
bytes still use the GPU format. The reader only decompresses requested chunks.
Use `readTextureMetadata` for the optional UTF-8 JSON from an editor product.

## Cook and read meshes

```powershell
$model = 'samples/borealshowcase/authoring/scenes/cornell_box_spheres/models/cornell_box_spheres.glb'
engine/build/bin/texturecooker/x64/Deploy/BorealTextureCooker.exe --mesh $model engine/build/Library/Windows/Cornell
```

Use a fresh output directory per model revision. The cooker writes one
`<guid>-<sub_id>.bmesh` per primitive. IDs come from `indexModelProducts`.
Repeated node/material keys use a geometry hash to distinguish primitives
without depending on import order. Unresolved identities fail the mesh cook.
Each file is published independently. A failed batch can leave partial output.
The cooker does not remove products from earlier revisions.

Scan this directory in read-only mode. Use `AssetRegistry::meshProducts()`
to enumerate product IDs and `AssetManager::loadMesh(id)` to load geometry.
Multiple products can share a source GUID. Duplicate full IDs are rejected.
A live handle keeps its decoded geometry available for reuse. The product
contains LOD0 and up to two simplified index buffers. Material slots are source indices. A cooked scene supplies the
corresponding material IDs, hierarchy and instance transforms.

## Cook a material library

```powershell
$root = 'samples/borealshowcase/authoring/scenes/test_pbr_material/models/gltf-test-pbr-material'
$cooker = 'engine/build/bin/texturecooker/x64/Deploy/BorealTextureCooker.exe'
& $cooker --material "$root/source/gltfTest_PBRMaterial.glb" engine/build/Library/Windows/PBR
```

Use a fresh product directory. This command writes named materials and their
texture views. A referenced material must have a unique product ID.
Unnamed materials derive their IDs from the sorted set of owning mesh IDs. A mesh
still stores its source material slot. Scene cooking maps those
slots to material IDs. This command does not change the Deploy staging path.

Scan the output in read-only mode and enumerate `AssetRegistry::materialProducts()`.
Call `AssetManager::loadMaterialWithTextures(id)` and retain the returned handle.
Its parameter indices address its local vector of texture handles. A missing
slot remains -1. Repeated IDs reuse one entry. `loadMaterial(id)` returns an
alias to the parameters when only the material state is needed. Missing
dependencies, wrong color spaces or damaged payloads fail the load.

External images use their sidecar GUID. The cooker creates missing sidecars.
Plain external sRGB color has sub-ID zero. The low six bits distinguish color
alpha, alpha mask, linear, normal, metallic-roughness and occlusion variants.
An embedded image uses its model GUID with bit 31 set and a one-based image
slot in bits 6 through 29. Recook the library if the model changes its texture
order. All lookups use the header ID, independently of the product filename.

## Cook and load a scene

```powershell
$cooker = 'engine/build/bin/texturecooker/x64/Deploy/BorealTextureCooker.exe'
& $cooker --scene samples/borealshowcase/authoring test_pbr_material engine/build/Library/PBR
```

Use a fresh output root separate from the source project. The input scene must
have a GUID sidecar, a models array and GUIDs for its models and HDR environment
when present. This path supports static mesh actors, node transforms, camera,
lights, terrain, foliage and scene settings. Terrain base and cover use the
first opaque lit glTF material and store its product ID, even when the source
has no geometry. Foliage keeps placement data and references an embedded hierarchy or a single mesh.
[Automated Deploy](build.md#select-levels) uses this command for eligible scenes
and stages unsupported levels through the legacy source path with a warning.

The cooker publishes `scenes/<name>.bscene` after writing the referenced
products to `products/`. Discard incomplete output on failure. No source model,
image, JSON scene or sidecar is required at runtime. Call
`SceneLoader::loadFromFile(name, root)` for conventional discovery or
`SceneLoader::loadByGuid(guid, root)` to locate a renamed scene. Names of mesh,
material and texture products have no bearing on resolution. The loader builds
one resource per hierarchy or distinct mesh/material pair and submits its decoded payload to the existing resource
manager. The model upload receives the decoded LODs in primitive order without consulting an external cache.

## Compression policies

The writer tries compression separately for each mip or geometry buffer of at least 1024 bytes.
Store the original bytes unless the saving reaches both 64 bytes and 5%.
The policy is a cooker option. The directory stores the resulting codec.

| Switch | Candidate |
|---|---|
| `--store` | Raw GPU blocks |
| `--lz4` | LZ4 block |
| `--zstd` | Zstandard level 3, default for editor products |
| `--max` | Zstandard level 9, default for runtime products |
| `--auto` | Try LZ4 and Zstandard 3. Prefer LZ4 within 5% of Zstandard size. |

MSBuild builds the pinned LZ4 and Zstandard sources as a static library via
CMake. No codec DLL is required. Compression does not encrypt any data.
The container is an individual asset, independent of future archive packaging.

## Binary layout

All integers are unsigned little-endian. No implicit padding or alignment gaps
are present. The fixed header occupies 48 bytes.

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 4 | ASCII `BAST` |
| 4 | 4 | Container version 2, readers also accept version 1 |
| 8 | 4 | 1 texture, 2 mesh, 3 material, 4 scene, 5 HDR environment, 7 reusable model |
| 12 | 4 | Type-specific schema version (3 for scenes, 2 for meshes, 1 for other products) |
| 16 | 16 | GUID bytes in AssetId order |
| 32 | 4 | Sub-ID, zero for standalone registry entries |
| 36 | 4 | Directory entry count, 1 through 4096 |
| 40 | 8 | Header and directory checksum |

Each v2 directory entry occupies 48 bytes.

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 4 | Kind |
| 4 | 4 | Index |
| 8 | 8 | Absolute file offset |
| 16 | 8 | Stored byte count |
| 24 | 8 | Decoded byte count |
| 32 | 8 | Checksum of the decoded bytes |
| 40 | 4 | Codec 0 Store, 1 LZ4 block, 2 single Zstd frame with known size |
| 44 | 4 | Flags 0 runtime or 1 editor-only |

Legacy v1 records contain kind, index, offset, byte count and checksum in
32 bytes. Their codec and flags are implicitly zero. Readers check the
original directory checksum before converting legacy records in memory.
The directory starts at offset 48. Nonempty payloads follow contiguously in
directory order and end exactly at EOF. All checksums use FNV-1a 64 with
offset basis 14695981039346656037 and prime 1099511628211. The header checksum
field is treated as zero when hashing the header followed by the directory.
Checksums detect corruption and provide no authenticity guarantee.

### Scene schema 3 and environment schema 1

A scene stores a single CBOR chunk (kind 1, index 0, at most 64 MiB decoded).
Its `settings` hold actors. A direct mesh placement stores the source GUID
in `asset_id`, the primitive sub-ID in `mesh_id` and the material sub-ID in
`material_id` (zero for the default material). Only that primitive and the
selected material's textures are loaded. A hierarchy placement references
an entry of the scene's embedded `library` by source GUID. Multiple placements
share that entry. Schema 1 with embedded hierarchies is still readable.
Schema 2 used separate hierarchy files and must be migrated or reimported.

Each library record contains ordered mesh and material sub-IDs, a node-transform flag, parent-first nodes
with local matrices and instances with mesh and node indices and transforms.
Matrices contain 16 floats in row order. Zero material IDs mark unused slots.
Each mesh material slot indexes the model's material table. Texture references
are resolved through each material. The runtime deduplicates views by full ID
within each model and rejects missing references.

HDR environments use a separate `.btex` schema. Chunk 1 stores two uint32
dimensions and chunk 2 stores linear RGBA32F pixels. The environment cache
accepts either this product or a source HDR image.

### Reusable model schema 1

A .bmodel uses type 7, a unique GUID, sub-ID zero and one CBOR document
chunk under the maximum compression policy. Type 6 is retired. The settings
object contains only transform_groups, models, point_lights and area_lights.
The shared object document's library is empty. Each mesh references a
primitive and its material slot by the existing cooked mesh reference.

Exactly one group has no parent. Its pose is identity. Group and leaf poses
are relative to that root, with parent_id retaining the internal hierarchy.
Lights attached by owner_id keep their local component offsets. The loader
remaps object IDs, parent links, owner links and component IDs together before
applying the placement transform once.

The editor saves expanded copies into each destination level. Packaging
follows the level's mesh, material and texture dependencies. The template
itself is unnecessary in the package. See [placement](editor.md#save-and-place-a-reusable-model).

### Material schema 1

The v2 directory contains uncompressed chunks with index and flags zero.

| Kind | Payload |
|---|---|
| 1 | 72-byte parameter record |
| 2 | Six 20-byte references, each a 16-byte GUID and uint32 sub-ID |
| 3 | Optional material name, at most 4096 bytes without a terminator |

The first three uint32 fields store the source material slot, alpha mode
(opaque, mask, blend) and flags (clamp U, specular-glossiness, double-sided,
unlit in bits 0 through 3). The following float32 fields store normal scale,
occlusion strength, roughness, metallic, alpha cutoff, specular RGB, emissive
RGB and base color RGBA. References follow base color, emissive, occlusion,
normal, metallic-roughness and specular-glossiness order. Zero means absent.
The first, second and sixth slots require sRGB. Other slots require linear data.

### Mesh schema 2

The v2 directory contains three mandatory chunks at index zero and up to two
additional index chunks in ascending LOD order. All flags are zero.

| Kind | Payload |
|---|---|
| 1 | Mesh index, primitive index, signed material slot (-1 for none), vertex count and base index count as five 32-bit integers, then two pairs of uint32 index count and float32 local error |
| 2 | 96 bytes per vertex, float32 position (3), UV (2), color (4), normal (3), tangent (4), normal, metallic-roughness, emissive and occlusion UVs (2 each) |
| 3 | uint32 triangle indices. Index 0 is mandatory. Indices 1 and 2 reuse the same vertices. |

An absent level has zero count and error and no chunk. Present levels must
have strictly decreasing index counts and finite, nonnegative, nondecreasing
errors. The cooker simplifies eligible opaque primitives during import.
Schema 1 has a 20-byte description and only the three base chunks. It loads as
LOD0 only. Reimport to generate new levels. New packages omit loose LOD files.

The sub-ID must be nonzero. The decoded buffers together cannot exceed 512 MiB.
Reject empty geometry, nonfinite vertex data, incomplete triangles and indices
outside the vertex range.

### Texture schema 1

The first chunk (kind 1, index 0) is six 32-bit fields in order.

| Field | Meaning |
|---|---|
| width, height | Each 1 to 16384. BC base dimensions must be multiples of four. |
| channels | Source component count from 1 to 4 |
| format | 0 RGBA8, 1 BC1, 3 BC3, 4 BC4, 5 BC5, 7 BC7. All UNORM. |
| sRGB | 0 or 1. BC4 and BC5 are linear only. |
| levels | Full chain from the base image down to 1 by 1 |

Each of the next `levels` chunks (kind 2) contains one tightly packed mip, starting at
index zero. Halve both dimensions with integer division and clamp each to one.
RGBA8 uses four bytes per pixel. BC1 and BC4 use eight bytes per 4 by 4 block.
Other supported BC formats use sixteen. Round each axis up to whole blocks.
D3D12 row and placement padding belongs to the upload buffer only.

In v2, a single trailing kind 3 chunk at index zero may hold up to 64 KiB of
editor metadata with flag 1. The description and metadata always use Store.
Mip blocks and the description must have flags zero. The texture schema is
still version 1. The reader derives every decoded size from validated dimensions
and format before allocating memory.

The existing image preparation code selects the format, including RGBA8 for
unaligned dimensions, BC3 for alpha and BC5 for compatible normal maps.
A single product has one color space. HDR, arrays, cubemaps and dual-view
material textures are outside this schema.

Unknown versions, mismatched IDs, invalid dimensions, unexpected sizes,
incomplete chains and checksum failures reject the requested read. Metadata
inspection does not hash unrelated pixels. Write through a temporary file and
replace the destination only after closing the complete file.

## Verification

Run `engine\tests\asset\check_scene.cmd` from an x64 Visual Studio developer
prompt after building Showcase Deploy. It cooks test_pbr_material, renames
products, loads by name and GUID and checks the model upload queue. Errors
during the negative tests for missing dependencies are expected.

Run `engine\tests\asset\check_material.cmd` from the same developer prompt to
compare imported parameters and mip chains for embedded GLB images and a
renamed external PNG product in both color spaces. The test also checks cache
reuse, a missing dependency and a damaged material.

Build Showcase Release and Deploy x64 with default profiling settings. Run
`engine\tests\asset\check_texture.cmd` from an x64 Visual Studio developer
command prompt at the repository root. The test cooks a Showcase PNG, loads
the product by GUID, tests partial reads and malformed files, then checks
all D3D12 mip rows against the prepared CPU bytes after a queue fence.
It also cooks Cornell Box spheres, verifies mesh identity and cache reuse,
compares D3D12 vertex and index readbacks against the imported primitives
and rejects a wrong ID and damaged payload.

Pass the packaged data directory as the optional first argument to also validate
the stock Showcase archive. The test uploads each material texture read through
the package reader and compares every mip row with the corresponding loose
`.btex` under `samples/borealshowcase/data`. It compares the separate HDR
environment reader on the CPU. Set the normal runtime key for an encrypted copy.

```bat
engine\tests\asset\check_texture.cmd samples\borealshowcase\build\bin\x64\Deploy\data
```

## Package the bundled scenes

After building Showcase Deploy x64, run this from the repository root:

```powershell
./engine/deploy/cook_scenes.ps1
# Or select one project:
./engine/deploy/cook_scenes.ps1 -Projects borealshowcase
```

The script discovers conventional scenes in each project's data/scenes folder.
It writes a fresh build/cooked-scenes-<batch> directory per project and keeps
the editable levels intact. For binary levels it copies the selected scenes,
meshes with embedded LODs, materials, texture views and environments by
reference, then verifies the archive. Only legacy source levels use import
and LOD generation. To import an external snapshot explicitly, select one
project and specify `-ImportRoot`. A failed batch is incomplete.

Use the matching executable with `--settings` and the absolute path to
`config/settings.json` for loose products or `packed/config/settings.json` for
the archive. These local settings contain absolute paths. Use normal Deploy
staging for a relocatable distribution. Save changes in Editor and rerun
packaging. This command does not change the default Deploy level list.

Run `editor\tests\check_binary_levels.cmd` from a Visual Studio x64 Native
Tools prompt after Editor Release and Showcase Deploy builds. It uses binary
products only, edits a level, reloads it by GUID, places a model in another
level, checks failure recovery and verifies terrain and foliage round trips.

## Deploy archives

For a distribution-specific environment, pass `-EnvironmentOverride <file.json>` to
[stage_scene.ps1](../engine/deploy/stage_scene.ps1) with a native selection. The
[Showcase recipe](../samples/borealshowcase/deploy/environment.json) identifies the scene,
the expected source HDR and the replacement by GUID. The cooker modifies only the
schema 3 scene copy before resolving its product references. A missing target, an
unexpected source, an invalid HDR product or another level retaining the source
environment fails staging. Other levels and original source products stay unchanged.

To check the stock archive in a developer shell at the repository root, run

```powershell
$sample = 'samples/borealshowcase'
$cooker = 'engine/build/bin/texturecooker/x64/Deploy/BorealTextureCooker.exe'
& $cooker --verify-package-products "$sample/build/bin/x64/Deploy/data" "$sample/data" `
    --environment "$sample/deploy/environment.json" motion_vectors test_pbr_material
```

`--stage-products` accepts the same optional `--environment` argument before the scene list.
Omit it for an exact copy of the development selection. Run
[check_binary_deploy.ps1](../engine/tests/asset/check_binary_deploy.ps1) for the staging
and rejection tests. The check uses private copies.

The staging script collects the selected levels in a temporary tree, builds content.pak,
verifies every block and loads each scene through SceneLoader. Only then
does it publish the selection. Settings and input live in the sibling config directory. UI and runtime
libraries also stay outside the archive. A mixed selection stays loose. Keep .pak-required with the
archive so a missing archive cannot silently select loose scene files.

BPAK v1 uses little-endian integers. Its 32-byte header stores magic, version,
encryption flag, index byte length, a 12-byte random nonce base and entry
count. Each index entry stores a uint64 byte length and a uint32 UTF-8 path
length followed by the path. Files follow in index order. The index and each
256 KiB data block (including a shorter last block) start with a 16-byte tag.
The reader derives offsets from the index and verifies records on access.
The archive retains the compression of the products. Plain packages use
a checksum for accidental damage only.

Set BOREAL_PAK_KEY_FILE to the absolute path of a binary file with exactly
32 random bytes outside the project, build output and version control.
Pass /p:BorealEncryptPak=true to MSBuild or -Encrypt to stage_scene.ps1.
Supply the same key to the runtime via its environment. To rotate keys,
generate a new key in the deployment secret store, rebuild the archives
and distribute the matching key separately. Keep the old key for rollback.
Never ship the test key. No key is embedded in the executable.

Encrypted archives use Windows CNG AES-256-GCM. Each record nonce combines
the random package base with the record offset by XOR. The header and
offset are authenticated together with the payload. Set
BOREAL_PAK_REQUIRE_ENCRYPTION=1 at runtime to reject unencrypted archives.
This policy applies to archive opens only. It does not authenticate loose
configuration files or prevent extraction on a client that can access the key.

From a Visual Studio x64 Native Tools prompt after Showcase Deploy, run
`powershell.exe -NoProfile -File engine\tests\asset\check_deploy.ps1`.
It exercises rollback, selection changes, source-free scene loads, random
reads, encrypted blocks, wrong and missing keys, corruption, legacy staging
and terrain with a foliage instance.
