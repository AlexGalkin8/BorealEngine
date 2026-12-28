# 073 — Reusable models and scene objects

Status: scene transform groups and light components implemented. Priority: P2. Stage: E10. Reusable .bmodel schema 1 supports expanded copies. Linked instances remain a proposal.

## Ownership

A level owns world settings and a forest of objects. A model owns a reusable
object subtree with one root. Both use the same object records, component
codecs and validation. A mesh can be placed directly in either document.
Importing a level does not create a model wrapping the whole level.

| Data | Owner |
| --- | --- |
| Level camera selection, sun, sky, fog, terrain, foliage and level settings | `.bscene` |
| Lamp pivot, local hierarchy, default meshes, materials and light settings | `.bmodel` |
| Placement, name, parent, enabled state and explicit differences | Scene instance |
| Geometry and LODs, surface properties, images | `.bmesh`, `.bmat`, `.btex` respectively |

## Shared records

- `ObjectRecord` has a document-local persistent ID, optional parent ID, display
  name, local transform, enabled flag and components. Transform lives on the
  object exactly once. Folders organize the Outliner and never affect transforms.
- `ComponentRecord` holds a persistent ID, kind, schema version and typed
  payload. Start with MeshRenderer, PointLight and ModelInstance. Allow one
  of each per object. A linked placement carries only ModelInstance in v1.
- MeshRenderer references a primitive by full `AssetId` (GUID and sub-ID)
  and optionally a material by its own full `AssetId`. This permits materials
  from other imports. One current mesh product is one primitive. Preserve
  source material defaults when importing. An explicit missing ID is an error.
- PointLight stores color, intensity, radius, source radius, shadow flag and
  enabled state. Derive its position from the object's world matrix. Keep
  radius in world units. Scaling a post must not change lamp intensity.
- ModelInstance references a model GUID and a sparse list of overrides.
  Do not allow scene references, model nesting or structural overrides in v1.
  Allow arbitrary depth of ordinary child objects.
- Validate unique IDs, parent links, roots, cycles, finite transforms,
  supported component versions and asset types before instantiating.
  Reject unsupported data without overwriting it.

## Current scene support

Transform groups can parent groups, mesh placements and standalone lights. Mesh actors can also own one point and one area light component. The [lamp test](../../editor/tests/binarylevelcheck.cpp) covers attached and standalone lights, Play, duplication and reload. The editor exports a group of direct mesh placements with standalone and attached lights. Each placement expands into fresh IDs. The linked instance workflow below remains future work.

## Street lamp fixture

The labels below stand in for persistent IDs. All transforms are local.
The asset root is identity at the foot of the pole. The placement supplies
the world transform. Pivot edits move children relative to the root.

```text
Lamp
  Pole           MeshRenderer(pole, painted_metal)
  Head           Transform at the top of the pole
    Housing      MeshRenderer(housing, painted_metal)
    Glass        MeshRenderer(glass, glass_material)
    Bulb         MeshRenderer(bulb, emissive)
                 PointLight(warm, intensity 12, radius 8 m, shadows on)
```

An offset emitter can be a child of Bulb. The emissive material controls
the visible bulb. A light override alone does not switch off its emission.
Use the Bulb object's enabled flag to hide both. Rotate Head and verify
that Housing, Glass, Bulb and the point light follow it, while Pole stays put.

## Resolution and editing

1. Load one immutable definition per model GUID. Resolve placement IDs in
   the scene. Use `(instance ID, local object ID, component ID)` to address a
   component in the expanded instance. Keep runtime handles out of files.
2. Apply overrides to instance state by local object ID, component ID and
   stable field ID. Object properties use a reserved object target. Use typed
   values, never array offsets, paths or display names. Missing overrides
   inherit. Revert removes an override even if its value equals the default.
3. Compute `world = parentWorld * local` parent first. The placement supplies
   the root transform exactly once. Propagate enabled state and update dirty
   descendants. Preserve imported matrices without lossy TRS decomposition.
4. Editing the definition changes all inherited values. Validate affected
   instances before publishing. Report removed targets or type changes and
   retain the working version until conflicts are resolved. Duplication gets
   a new placement ID. Unpack creates fresh scene IDs and remaps references.
   Undo and redo restore the same IDs, transforms, overrides and selection.
5. In the Asset Browser show one assembled thumbnail, mesh/material/light
   counts and dependencies. Double-click opens the definition in an isolated
   preview. Place Model creates a link. Place Mesh still creates a standalone
   object. Offer Save Selection as Model with a pivot and an explicit option
   to replace the selection. Keep asset publication separate from scene undo.
   No drag-and-drop dependency.

## Runtime and persistence

Build on [Actor and ActorComponent](../../engine/include/engine/scene/actor.h)
and [Scene](../../engine/include/engine/scene/scene.h). Keep component ownership
on actors. Scene owns actors and resolves parent IDs without owning cycles.
Actors own MeshRendererComponent, PointLightComponent and AreaLightComponent as applicable. In the transition,
adapt mesh objects to StaticMeshActor and maintain the existing flat point
light list as derived render data. Route edits back through the owning
component. Never serialize the derived list a second time. Publish resolved
world transforms and lights to the existing render snapshot. Release instance
registrations on removal and keep shared asset handles alive for other users.

Propose scene schema 4 and a distinct type tag for the new model format.
Retire the old type 6 permanently. Reject obsolete model files with a clear
diagnostic. Reuse the binary container, dependency scanner and package reader.
Keep schema 3 scenes readable and migrate only on explicit save. Preserve
scene GUIDs, node overrides, repeated instances and direct mesh placements.
Convert imported hierarchies to local nodes with child renderers for additional
primitives. Preserve separate light data as standalone objects on migration.
Do not silently reintroduce separate hierarchy files. Package reachable model,
mesh, material and texture IDs once, including override-only dependencies.

## Implementation sequence and acceptance

1. [055](055-editor-object-identity.md) — persist IDs for meshes and lights,
   parent transforms and component ownership. Build the lamp inside a scene.
   Save, reorder, rename and reopen. Verify that no light is duplicated.
2. [056](056-editor-multi-selection.md) and [057](057-editor-asset-validation.md)
   — save the subtree, preview it in the [browser](058-editor-content-browser.md)
   and place two links. Verify the original mesh-only workflow and use meshes
   and materials from different source GUIDs.
3. [059](059-editor-materials.md) — give lamp B a different housing material
   and intensity 4. Change source intensity from 12 to 18. A must read 18,
   B must read 4. Revert B's intensity and expect 18 with its material intact.
   Test source rename, removed targets, failed save, unpack and undo/redo.
4. Open two levels sharing one model, remove one instance and compare Play
   with Deploy. Verify light counts, pivots, override-only resources and
   dependency deduplication. Reopen all 12 existing scenes before migration.
