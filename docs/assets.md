# Project assets

## Editable binary levels

New levels use `.bscene`. Editor and runtime resolve the same products by
GUID and sub-ID. In a binary project **Refresh** reads the asset index
without generating sidecars. Ctrl+S preserves the scene GUID and checks
the dependencies before replacing the file. Mesh products store primitives.
Each scene stores its own hierarchy, local transforms and instance references.
Use **Place mesh** to add one primitive with its own transform. To move a mesh
between projects, include its material and texture dependencies.

Deploy selects the referenced products, including the LODs inside each mesh,
and packs the existing bytes. The optional import inputs may live outside
the project. See [archive checks](cooked-assets.md#deploy-archives).

## Organize binary assets

In **Tools > Asset Browser**, use the folder tree, double-click folder tiles,
or follow the path buttons. Search spans all folders. Double-click an asset
or enable **Details** to inspect it and follow its dependencies.

Right-click the background to create a folder in the current directory.
Right-click a folder in the tree or grid to create a child folder. The
context menu on editable items also offers the following commands.

- **Rename** changes the name while preserving the file extension.
- **Move** lists destinations under the data root and protects existing files.
- **Delete** asks for confirmation and moves the selection to
  `.asset-trash/<recovery-id>/<original-relative-path>` beside the data root.
  To restore an item, move it back to its original location and use **Refresh**.

Visible tiles request 64 by 64 previews on a background worker. Textures
use a suitable mip. Material spheres approximate base color, roughness,
metallicity and emission. Models, meshes and binary levels show shaded
geometry in an orthographic view. Level previews show model actors only.
Empty, unsupported or oversized previews display the extension. Refresh
clears the thumbnail cache.

The browser updates the index after each operation. GUIDs and sub-IDs stay
inside the files. Moves and renames do not rewrite dependent assets.
Save the current level before deletion. References from outside the
selection block deletion, including material texture slots. Resolve any
index errors first. Archives, level files, source files and folders containing
unmanaged files or links are protected. Manage levels through the level editor.

## Import and move legacy source files

In legacy projects the first scan and **Refresh**
create missing [metadata files](file-formats.md#asset-metadata) in the project
data directory. Keep each source and its `.meta` file in version control.
Refresh after external changes. Select an entry to inspect dependencies and
reverse references, copy its GUID or place a model. Check **Import issues**
before saving a level.

Legacy source image previews support encoded files up to 128 MiB and images up to 32 megapixels.

- Move the source and its sidecar together to preserve references.
- Copy only the source to create an independent asset with a new GUID.
- Restore a lost sidecar from version control. Two sources with the same GUID
  are both excluded from lookup. Move the unintended duplicate out of the
  data directory or give the copy a fresh identity and refresh.
- Keep relative paths inside glTF, OBJ and MTL valid when moving their files.
  The index reports missing dependencies. It does not rewrite source formats.

The registry recognizes GLB, glTF, OBJ, FBX, MTL, HDR, PNG, JPEG, TGA and
`scenes/<name>/<name>.json`. External glTF buffers are file dependencies.
FBX indexing covers the model itself. External FBX dependencies are not indexed.
Standalone texture import accepts boolean `srgb` (default true) and `normal`
(default false) in `import_settings`. Normal maps always use linear data.
Textures embedded in models follow their material usage.

## Scene compatibility and Deploy

Open a path-based level and save it in Editor to migrate its project
references. The editor retains path hints alongside `asset_id` for model
entries and terrain layers or foliage, and `environment_id` for the
environment. External files may remain path-based. A GUID takes precedence
over its path hint. Missing, duplicated or incompatible IDs fail resolution
even if a different file now occupies the old path. Reopen the scene before
intentionally assigning a replacement environment or terrain asset at a
previously used path. The open editor retains its original GUID for undo.

Runtime and Deploy resolve GUIDs with a read-only index. Deploy cooks eligible
scenes into binary products and retains their GUID links. Legacy levels use
package-relative paths and a rewritten JSON copy. Both run without sidecars.
Rebuild Deploy packages when the cache format changes.

## Cooked scenes, textures, meshes and materials

See [Cooked asset formats](cooked-assets.md) for `.bscene`, `.btex`, `.bmesh` and `.bmat` cooking,
the binary layout, loading by GUID and the GPU readback check.

## Ownership and cache

[AssetRegistry](../engine/include/engine/asset/assetregistry.h) indexes one
data root. Keep its snapshot alive and unchanged for the lifetime of its
[AssetManager](../engine/include/engine/asset/assetmanager.h). Use a fresh
manager after reindexing. The manager keeps weak references. Typed handles
own immutable CPU data. A named product handle also keeps its parent alive.
Product names must be unique and stable. Renaming a product changes its
sub-ID. Anonymous or ambiguous products can still be used through the model.

Scene loading shares geometry and transfers mutable texture staging to the
upload path. Binary meshes pass their prepared index buffers directly to the
upload queue. GPU resources remain under renderer ownership. The local import
data cache wraps prepared texture mips and mesh LODs in a versioned BDDC
header with a key, payload length and checksum. Preparation rebuilds invalid
entries from source. Concurrent workers serialize writes for the same key.

## Regression check

Build Editor in Release x64, then run `editor\tests\check_assets.cmd`
from an x64 Visual Studio developer command prompt at the repository root.
The test uses a fresh directory under `engine/build/versioncheck` and a copy
of Cornell Box. Expected negative cases log duplicate and unresolved GUIDs.
The test exits with zero on success. Inspect placement and refresh separately
in the editor.
