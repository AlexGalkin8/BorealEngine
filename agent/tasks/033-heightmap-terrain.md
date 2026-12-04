# 033. Render a small heightmap terrain

Status: Terrain creation, sculpting, in-play craters, terrain walking, and persistent grass and soil coverage implemented for M7.

## Flat terrain slice

- Create a 64 × 64 m flat heightfield in Terrain Editor. The 4 × 4 chunks
  share a 0.25 m grid and use one opaque PBR material.
- Use the existing mesh submission, depth prepass, G-buffer and directional
  shadow paths. Terrain GPU buffers are managed by the existing resource manager.
- Debug x64 Editor and BorealTerrain builds passed. In `terrain_test`, creation,
  Undo, Redo, saving, restart and Play were verified visually. The scene stores
  a versioned flat terrain definition.

## Trench editing

- Drag a line with **Dig Trench** in Terrain Editor. The outline previews the
  width. Applying the cut records one edit using immutable heightfield snapshots.
- Only affected chunk meshes are replaced, including neighbors whose normals
  depend on changed samples. The mesh buffers retire on the direct queue fence.
- The [CPU regression check](../../engine/tests/scene/terraincheck.cpp) covers
  the shared floor, normals, chunk revisions, and surface picking. The Debug
  Editor rendered a continuous cross-chunk cut in `terrain_test` and restored
  both surfaces through Undo and Redo.
- **Save Level** writes final nonzero heights as `[index, height]` pairs in
  terrain version 2. Indices address the shared row-major grid. Flat terrain
  still uses version 1.
- In a BorealTerrain test copy, **Save Level**, switching to a flat level,
  and reopening `terrain_test` restored the cross-chunk trench. Saving again
  produced an identical terrain block with 5,122 nonzero samples.

## Sculpt brushes

- **Raise** and **Lower** apply a circular falloff along the mouse path.
  Strength is the maximum change in meters per stroke. The closest point on
  the path determines the contribution, including where the stroke overlaps.
- The Debug CPU check covers both signs, shared height and normal data, and
  reconstruction of the edited grid from saved height samples.
- In Release Editor, Raise created a hill spanning the shared corner of four
  chunks in a BorealTerrain copy. Undo, Redo, and a Lower drag were verified.
  Save Level and a same-session reload preserved all 4,371 saved heights.
- **Smooth** uses a weighted 5 × 5 neighborhood from the stroke's original
  heightfield. Radius controls the footprint and strength controls the blend.
  The CPU check covers a step at a chunk boundary and flat terrain.
- In Debug Editor, a Smooth stroke in a BorealTerrain copy reduced the height
  difference between two samples at the shared edge from 3.04 m to 1.21 m.
  Undo restored the original samples, and Redo and reloading restored all
  4,904 saved nonzero heights exactly.
- **Flatten** blends toward an editable target height that can also be picked
  from the terrain. At full strength, the inner half of the brush radius is
  level, with a smooth falloff to the edge. The viewport previews both the
  footprint and the target elevation.
- In Debug Editor, Flatten leveled all 81 checked samples around a shared
  corner of four chunks to the same height. Undo restored the original sample
  data. Redo and a save-load-save cycle preserved all 5,371 nonzero heights
  exactly in the BorealTerrain test copy.

## Terrain walking

- FPS cameras in Play use a single ground contact point and sample the same
  triangles as the terrain mesh. Horizontal substeps allow gentle slopes and
  block steep uphill movement; gravity handles drops.
- The terrain regression check covers descent, landing, seam continuity,
  steep uphill slopes, and terrain boundaries. A separate check loaded the
  saved BorealTerrain scene and ran the Play camera from the bank to the
  floor at Y = −2.75 m and across X = 0 with the same support height.
- In Release Editor, Play loaded the saved trench, descended with lateral
  movement, and stayed on the floor while moving along the trench.

## Runtime crater and persistence

- The Crater brush and the BorealTerrain Play action both call
  `Terrain::crater`. Play publishes the new heightfield before camera ground
  contact and terrain rendering on the same frame. Only chunks with changed
  heights or normals get new mesh revisions.
- **Stop and Keep Terrain Changes** transfers the simulation terrain back
  as one edit while the original level is still active. **Save Level** writes
  its heights through the existing terrain format.
- Debug Editor verified the brush and Undo/Redo, the Play action, retaining
  the crater on stop, and a save-load-save cycle. The center at the four-chunk
  corner reached −1.25 m and all 1,245 saved heights matched bit for bit.
  An additional crater made in a later Play session was discarded with Esc.
- CPU regression checks in Debug and Release cover the four chunk revisions,
  the first step after losing support, the landing, traversal across the seams,
  and ground contact on the reconstructed terrain.

## Crater timing

Two Debug x64 standalone runs at 1280 × 720 used a fixed camera. Each run
recorded 120 flat frames and 120 frames with a fresh 5 m-radius, 1.25 m-deep
crater after 120 warm-up frames. Each edit started from the flat heightfield and its center
alternated between X = −0.25 m and X = 0.25 m at Z = 0 to update four chunks.

| Stage | Median | p95 |
| --- | ---: | ---: |
| Engine frame interval, flat | 2.75 ms | 3.07–3.24 ms |
| Engine frame interval, one crater per frame | 14.49–14.83 ms | 15.84–18.32 ms |
| CPU crater edit during the runs | 0.35 ms | 0.41–0.44 ms |
| CPU chunk mesh generation and buffer upload | 11.19–11.44 ms | 11.87–13.85 ms |
| CPU ground contact during the runs | 0.0035–0.0037 ms | 0.0044–0.0067 ms |
| CPU scene load with the saved Play crater, warm file cache | 20.22 ms | 24.39 ms |

The frame intervals are from the engine loop. The separate CPU load check
measured 200 loads of the actual saved level with 1,245 changed heights,
excluding GPU upload. Collision reads the new triangle surface directly and
has no separate build step. A successful edit copies the 257 × 257 height
snapshot even though mesh updates are local.

## Terrain material

- Terrain Editor assigns one opaque metallic-roughness glTF material to a
  level, with an editable tile size in world meters. The terrain G-buffer
  shader uses world X/Z on gentle slopes and blends three projections on
  steeper surfaces. All chunks sample the same world-space coordinates.
- The material reference and tile size are saved separately from the versioned
  height samples. A height edit keeps the material and refreshes only affected
  chunk meshes. Editing the tile size replaces the terrain vertex buffers once.
- The two BorealTerrain levels use a 2 m soil tile. Debug Editor verified a
  textured trench in the albedo view, a crater deformed in Play, assigning and
  clearing the material, and Undo/Redo across a tile size edit.
- In a test copy, Save Level and reopening restored the assigned material and
  4 m tile size. Re-saving preserved all 1,245 crater heights bit for bit.
  The CPU load check covered all three texture maps, the Play clone, and
  fallback for old levels. Deploy staging preserved the asset and its maps.
- Debug Editor rendered the saved crater and the trench albedo view with
  the separate terrain G-buffer pipeline.

## Exposure mask

- A shared 8-bit sample grid stores exposed soil. Trench and crater cuts add
  exposure in proportion to the removed depth and fully uncover soil after
  0.30 m. The terrain G-buffer interpolates the mask across the same triangles
  used for ground contact and blends the two world-projected materials at the
  transition.
- Version 3 stores sparse exposure samples alongside heights. Old levels
  still load with an empty exposure mask. The cover material is optional.
- In Debug Editor, a Play crater across the four-chunk corner uncovered soil.
  Undo/Redo restored both states. A save-load-save round trip preserved all
  1,245 heights and 1,225 nonzero mask samples exactly. The CPU regression also
  verified trench exposure across a seam and accumulation from shallow cuts.

## Paint terrain cover

- Paint Cover blends toward grass or bare soil with an adjustable radius
  and strength. A stroke uses the closest path segment per sample and applies
  on release as one undoable edit. Painting changes only the exposure mask
  and updates the chunk meshes that share the changed samples.
- Debug Editor verified both paint modes and Undo/Redo. The soil trail
  crossed both central seams on flat terrain. A Play crater overlapped the
  trail, and 550 painted samples outside the crater kept their exact values.
  Reopening and saving again preserved all 1,245 heights and 1,781 mask samples.

## Heightmap import

- Terrain Editor reads a 257 × 257 grayscale 16-bit PNG into the current
  shared grid. The import dialog previews the relief and maps black and white
  to world heights. Applying it records one undoable edit and retains
  the saved terrain cover.
- Debug Editor imported the sample hills and valley and checked Undo/Redo.
  All 66,049 heights matched the decoded PNG to within 0.000001 m. A painted
  trail and an overlapping Play crater were saved and reopened. Re-saving
  preserved all 17,248 nonzero heights and 1,724 mask entries exactly.
- A CPU check loaded the saved level, traversed both seams of the crater,
  and climbed the imported hill to 7 m. Ground contact agreed with the
  terrain raycast throughout.

## Terrain dimensions

- Terrain Editor creates 64 × 64 m or 128 × 128 m terrain. Import selects the
  corresponding size from a 257 × 257 or 513 × 513 PNG. Both maps use 16 m
  chunks and 0.25 m cell spacing. Coverage in the overlapping world area
  survives a change of size.
- The scene format stores the chunk count beside the existing height and mask
  data. A size change replaces the chunk meshes as a group and retires the
  previous GPU buffers on the direct-queue fence.
- Debug Editor created a flat 128 m terrain and imported the larger sample.
  A trail crossed seven chunk boundaries, and a Play crater touched four
  chunks centered at X = Z = −48 m. Reopening the old 64 m level and returning
  to the 128 m level preserved all 74,420 heights and 6,341 mask values.
- A CPU check loaded both scene sizes and matched the walker to the terrain
  raycast for all 136 steps through the saved outer crater.

## Standalone checkpoints and level reset

- `Engine::requestLevelReset` reloads the active level through the scene
  change pipeline. The standalone debug Scene menu and BorealTerrain's F8
  action use it. The authored scene and camera spawn are restored on activation.
- BorealTerrain saves a level slot with F5 and restores it with F9. The slot
  stores height samples, the exposure mask and the camera pose. Loading
  validates the level name, grid, camera type and file contents before
  applying the checkpoint. The slot is replaced atomically.
- A Debug D3D12 integration run saved a crater in `terrain_play`, reset the
  level, and restored the checkpoint. A second process started from the
  authored level and restored identical heights, mask and camera pose. The
  authored scene file's SHA-256 matched before and after.
- A CPU check covered 64 m and 128 m grids and verified walker contact against
  the terrain raycast for 136 steps across each restored crater. A missing,
  malformed or mismatched save preserved the live scene. Desktop input and
  the debug menu were inspected in source.

## Follow-up

- Add a reference slope and an object casting a shadow onto the terrain.
  Check occlusion, normals and shadowing from multiple camera positions.
- Measure GPU passes before adding chunk culling and LOD.
