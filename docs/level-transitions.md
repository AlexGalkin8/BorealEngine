# Runtime level transitions

In BorealShowcase, press **F6** to open the level menu. Click a destination
or use **Up / Down** and **Enter**. The RmlUi overlay shows the level name
while the request is pending and reports a failed load. Debug and Release
also expose **F1 → Scene → Restart Level** to reload the active scene.

## Game API

`Engine::run` accepts `GameUpdate`, a callback receiving `Engine&` and frame delta in seconds.
Call `requestSceneChange("next_level")` once from the main thread when a game
event requires a transition. Pass a level name from `getSceneNames()`. The
loader looks for `scenes/<name>/<name>.json` under the configured data root.
Use `requestLevelReset()` to reload the active scene from its authored data.

| Result | Meaning |
|---|---|
| `kPending` | The engine accepted the change or reset and will process it on a subsequent frame. |
| `kInvalidName` | The call rejected the name and preserved the previous result. |
| `kSucceeded` | The destination activated, or the requested level was already active. |
| `kLoadFailed` | Scheduling or loading failed. The existing level remains active. |
| `kNone` | No result has been recorded yet. |

The immediate return is `kPending` or `kInvalidName`. An empty name, a path
separator, or a trailing space or period triggers `kInvalidName`. A valid
name can still fail later if its file is missing. Poll
`getLastSceneChangeResult()` for the latest accepted name and status.
`getActiveSceneName()` reports the active level.

## Preparation and activation

The engine loads its startup scene synchronously. Later transitions follow
these steps.

1. The main thread snapshots the CPU models backing resident GPU entries.
   A worker reads the destination scene while the current scene stays active.
   On a matching model path it shares immutable geometry, materials and node
   data. Actors, transforms, camera and lights are still built for the new
   scene. A missing model goes through the regular importer.
2. For models missing from the GPU cache, worker jobs prepare mesh levels of
   detail and material textures, including mip chains.
3. The main thread creates resources and submits static geometry to Copy
   and material textures to Direct. A GPU wait on Direct joins geometry before
   activation. Resource creation and CPU staging can still cause spikes.
4. When the batch returns a nonzero fence, the engine polls it before activation.
5. Activation applies the destination's exposure and resets motion and exposure
   history. Only the latest accepted destination can activate. Superseded work
   may finish in the background.

Requesting the active name through `requestSceneChange` succeeds without a
reload. A subsequent accepted change also supersedes a pending reset.

### CPU asset lifetime

The snapshot copies paths and shared references. It does not duplicate mesh
streams or retain another texture upload payload. The worker never consults
the live renderer cache. Models remain protected from budget eviction while
the job holds the snapshot. Once it finishes, only models referenced by the
loaded scene stay pinned through preparation and activation. Cancelled loads
release their references when discarded.

The lookup follows the renderer's exact path keys. It assumes model files
remain unchanged during a run. A GPU cache eviction removes that model from
future snapshots. Terrain material files and HDR environments have separate
loading paths. Ray tracing acceleration structures are still scene-specific.

## Editor Play

Play starts from a copy of the edited scene. During Play, `getGameScene()`
and `getActiveSceneName()` refer to the simulation. A successful level change
replaces the simulation scene. Stopping Play clears the transition result,
discards any pending load, and restores the editor's exposure.

## Packaged games

Use **Scene > Package Project...** to include the startup level and every
reachable destination. See the [editor packaging guide](editor.md).

## Source references

- [Public engine API](../engine/include/engine/engine.h)
- [Scene-change state machine](../engine/source/engine/source/engine.cpp)
- [Worker job API](../engine/include/engine/core/jobs/jobmanager.h)
- [Mesh and texture preparation jobs](../engine/source/scene/source/resourcemanager.cpp)
- [Model upload batch](../engine/source/render/source/rendermeshcache.cpp)
- [Showcase menu and loading overlay](../samples/borealshowcase/source/ui/loadingscreen.cpp)
