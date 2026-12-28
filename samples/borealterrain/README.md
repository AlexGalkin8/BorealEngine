# BorealTerrain

BorealTerrain is the development sample for deformable terrain. Its startup level, `terrain_test`, shows a flat 64 × 64 m terrain with 4 × 4 chunks and a 0.25 m sample spacing.

## Run the sample

Open [BorealTerrain.slnx](BorealTerrain.slnx) in Visual Studio 2026, select
**Debug | x64** or **Release | x64**, and run **BorealTerrain**. See the
[build guide](../../docs/build.md) for dependencies.

For a direct launch after building, run the following from the repository root.

```powershell
Set-Location .\samples\borealterrain
.\build\bin\x64\Debug\BorealTerrain.exe
```

Open **F1 > Scene > terrain_play** to start at ground level. The
[input configuration](config/input.json) binds **F** to a crater at the camera
aim point. In the standalone game, **F5** saves a checkpoint, **F8** restarts
the level and **F9** restores its checkpoint. The sample ignores these actions
while a level switch is pending.

## Open in the editor

Run **Editor** from the engine solution. Choose **Open Project** and select
[BorealTerrain.borealproject](BorealTerrain.borealproject). Use **Scene >
Open Level** to switch between `terrain_test` and `terrain_play`. **F** frames
a selection in object editing mode and creates a crater during Play. Save
changes from Play with **Play > Stop and Keep Terrain Changes**, then
**Scene > Save Level**. See the [editor guide](../../docs/editor.md).

## Set the terrain material

1. Open **Tools > Terrain Editor > Material**. Both sample levels start with a 2 m ground tile.
2. Use **Choose Material...** to select a glTF or GLB inside the project's `data` directory. The terrain uses material zero with opaque metallic-roughness PBR. **Clear Material** restores the default ground color.
3. Change **Tile Size (m)** and press **Enter** to apply it. Undo/Redo restores the previous material and size.
4. Save the level and switch away and back. The material asset path and tile size should be restored. Dig a trench or place a crater across the terrain center to check that the pattern stays aligned across chunks.

The maps in `import/materials/soil` are from [Dirt by Charlotte Baglioni, Poly Haven](https://polyhaven.com/a/dirt), released under CC0. The sample uses the 1K diffuse and OpenGL normal maps and the packed occlusion, roughness and metallic map.

## Expose soil under grass

Both sample levels use grass as `terrain_cover` and soil as `terrain_material`.
The two layers have separate tile sizes. The grass maps come from
[Leafy Grass by Charlotte Baglioni, Poly Haven](https://polyhaven.com/a/leafy_grass) under CC0.

1. Open **Scene > Open Level > terrain_play**, start **Play in Viewport**, and press **F** before moving. The crater crosses the shared corner of four chunks and exposes soil inside the grassy rim.
2. Choose **Play > Stop and Keep Terrain Changes**. **Undo** and **Redo** restore both the surface and its cover.
3. Choose **Scene > Save Level**, open `terrain_test`, and reopen `terrain_play`. The boundary between grass and soil should match the saved crater.
4. Use **Dig Trench** in Terrain Editor to expose soil along a line. Shallow cuts remove only part of the cover and repeated cuts accumulate.

## Paint terrain cover

1. In `terrain_play`, choose **Tools > Terrain Editor > Paint Cover**.
2. Select **Bare Soil** or **Grass**, then set **Radius** and **Strength**. The outline is amber for soil and green for grass. Drag across the center of the terrain, then release to apply the stroke. **Esc** cancels it.
3. Use **Undo** and **Redo** to compare the two cover states. At 100% strength the inner half of the brush radius reaches the chosen cover, and the outer half fades into the original mask.
4. Start **Play in Viewport**, press **F** with the camera aimed near the trail, and choose **Stop and Keep Terrain Changes**. Save the level and reopen it. The trail and the crater should both be visible.

## Paint grass

1. Open **Tools > Foliage**. Each binary level embeds its grass hierarchy and references the same mesh products. Use **Choose Grass Mesh...** to select a `.bmesh`.
2. Set the brush radius, density, and scale variation. Drag across the terrain, then release to apply the stroke.
3. Paint a bare-soil trail with **Terrain Editor > Paint Cover**, then paint grass across it. The bare part of the trail stays clear.
4. Enable **Erase** to remove grass. Each painted or erased stroke has one Undo and Redo operation. Save and reopen the level to restore the foliage layer.

## Exercise terrain creation

### Import a heightmap

1. Open `terrain_play` and choose **Tools > Terrain Editor > Import Heightmap...**.
2. Select a 16-bit grayscale PNG. `data/heightmaps/hills_and_valley.png` (257 × 257) makes a 64 × 64 m terrain. `data/heightmaps/wide_valley.png` (513 × 513) makes a 128 × 128 m terrain. Columns run along +X and rows along +Z.
3. Set **Black height (m)** and **White height (m)**. The sample uses 0 m and 10 m. Check the top-down shaded preview and choose **Import**.
4. Use **Undo** and **Redo** to compare the imported shape and size. When the size changes, the existing cover is preserved at the same world coordinates in the shared area. **Save Level** stores terrain dimensions and heights directly.
5. Paint a trail across the floor of the valley with **Paint Cover**, then start **Play in Viewport** and press **F**. Keep the terrain changes, save, and reopen the level to check the hills, crater, and trail together.

### Create a flat terrain

1. Choose **Scene > New Level...** to start with an empty level.
2. Open **Tools > Terrain Editor**, select **64 × 64 m** or **128 × 128 m** under **Size**, then click **Create Terrain**. Both sizes use 16 m chunks and 0.25 m sample spacing.
3. Choose **Edit > Undo Create Terrain** and verify that the terrain disappears. Choose **Redo Create Terrain** to restore it.
4. Save the level, open a different level, then reopen the saved level. The terrain should appear at the same position.

## Dig a trench

1. In `terrain_test`, choose **Tools > Terrain Editor** and select **Dig Trench** from **Tool**.
2. Set **Width** and **Depth** in meters. Drag with the left mouse button from one side of the terrain center to the other. Release to apply the outlined cut. Escape cancels the drag.
3. Check that the cut continues through the shared chunk boundary. Choose **Edit > Undo Dig Trench** and **Redo Dig Trench** to compare the two surfaces.
4. Choose **Scene > Save Level**. Open another level or restart the editor, then reopen the saved level. The trench should have the same shape through the chunk boundary.

## Sculpt a hill

1. Choose **Raise** or **Lower** from **Tool** in Terrain Editor. Set **Radius** and **Strength** in meters. Strength is the maximum height change per stroke.
2. Use the circular outline to position the brush. Click to make a single imprint or drag to paint along a path. Release the mouse to apply the stroke, or press **Esc** to cancel it.
3. Place the brush over the terrain center to span the shared chunk corner. Check the shape through **Undo** and **Redo**, then save and reopen the level.

## Smooth a slope

Select **Smooth** from **Tool** and set the brush radius in meters and strength as a percentage. Click or drag over a sharp slope, then release to blend the heights toward their neighbors. Use **Undo** and **Redo** to compare the slope before and after smoothing. Save and reopen the level to verify the result.

## Flatten a platform

1. Select **Flatten** from **Tool**. Enter **Target Height** in world meters, or click **Pick Height** and sample the terrain in the viewport.
2. Set the radius and strength. The outer outline marks the brush footprint, and the inner ring shows the target elevation. At 100% strength the inner half of the radius reaches the exact target height.
3. Apply a stroke over a chunk boundary, check **Undo** and **Redo**, then save and reopen the level.

## Create and keep a crater in Play

1. Open **Scene > Open Level > terrain_play**. Its FPS camera starts on flat terrain and points at the shared corner of four chunks.
2. Start **Play in Viewport** and press **F** before moving. The action makes a bowl with a 5 m radius and a 1.25 m depth at the camera aim point. Hold **W** to descend, cross the center and climb the opposite bank.
3. Choose **Play > Stop and Keep Terrain Changes** to transfer the terrain back to the editor as one undoable edit. **Stop** and **Esc** discard the Play session's edits.
4. Choose **Scene > Save Level**, switch to `terrain_test`, and reopen `terrain_play`. Start Play again to walk the saved crater.
5. To try the same operation in edit mode, select **Crater** in Terrain Editor. Set the radius and depth, use the circular outline to aim, and click once. Use **Undo** and **Redo** to compare the two surfaces.

The **F** action is defined in BorealTerrain's input configuration and is also available in the standalone sample. The editor menu is used to keep a Play session's terrain in a level.

## Save, restart, and restore a standalone level

Open `terrain_play` from the **F1 > Scene** menu in the standalone Debug or
Release sample. Press **F** at the starting position to make a crater across
four chunks. Walk toward it and press **F5** to save the terrain heights, cover
mask, and camera pose in the level's slot. Press **F8** or choose **F1 > Scene >
Restart Level** to reload the authored level and return to its starting camera.

Press **F9** to restore the checkpoint and walk across the crater. Close the
application, relaunch it, and open the same level. The authored terrain loads
first. Press **F9** to restore the checkpoint again. The slot for this level is
`%LOCALAPPDATA%/borealterrain/saves/level-terrain_play.sav`. The level JSON stores the authored scene.
The checkpoint stores the sample's terrain and camera state, with camera
vertical velocity reinitialized on load. Restoring a checkpoint requires a
matching level name, terrain dimensions, camera type and save format.

## Walk the saved trench in Play

1. In the reopened level, select **Camera** in Outliner. Place the FPS camera on the bank of the trench near a chunk boundary and point it along the trench.
2. Start **Play**. Use **A** or **D** to move down one side, then use **W** to follow the bottom across the boundary. Hold the right mouse button to look around.

The FPS camera in Play uses a ground contact point on the heightfield and an eye height of 1.7 m. It follows gentle slopes, falls into steep drops, and stops at steep uphill slopes. In the editor viewport, the camera can fly over the scene.
