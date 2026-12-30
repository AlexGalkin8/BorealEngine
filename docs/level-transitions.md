# Runtime level transitions

In BorealShowcase, press **F6** to open the level menu. Click a destination
or use **Up / Down** and **Enter**. The RmlUi overlay shows the level name
while the request is pending and reports a failed load. Debug and Release
also expose **F1 → Scene → Restart Level** to reload the active scene.

## Game API

`Engine::run` accepts `GameUpdate`, a callback receiving `Engine&` and frame delta in seconds.
Call `requestSceneChange("next_level")` once from the main thread when a game
event requires a transition. Pass a level name from `getSceneNames()`. The
loader looks for `scenes/<name>.bscene` or `scenes/<name>/<name>.bscene` in
the data root or package. Loose projects also support the legacy
`scenes/<name>/<name>.json` fallback.
Use `requestLevelReset()` to reload the active scene from its authored data.

| Result | Meaning |
|---|---|
| `kPending` | The engine accepted the change or reset and will process it on a subsequent frame. |
| `kInvalidName` | The call rejected the name and preserved the previous result. |
| `kSucceeded` | The destination activated, or the requested level was already active. |
| `kLoadFailed` | Scheduling, import, preparation or a recoverable model upload failed. The existing level remains active. |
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
   detail and material textures, including mip chains. When a job reports
   failure, the engine waits for the rest of the batch to release its inputs,
   skips the upload and discards the destination. A failure from a superseded
   request leaves the newer request pending.
3. The main thread creates resources and submits static geometry to Copy
   and material textures to Direct. A GPU wait on Direct joins geometry before
   activation. Resource creation and CPU staging can still cause spikes.
4. When the batch returns a nonzero fence, the engine polls it before activation.
   An incomplete model upload keeps the previous level active. Request the
   destination again once enough memory is available. A terminal queue failure
   [stops rendering](rendering.md) because further GPU work is unsafe.
5. Activation applies the destination's exposure and resets motion and exposure
   history. Only the latest accepted destination can activate. Superseded work
   may finish in the background.

Starting or stopping Play discards any pending destination from the previous
session, even when both sessions request the same scene name.

Requesting the active name through `requestSceneChange` succeeds without a
reload. A subsequent accepted change also supersedes a pending reset.

### CPU asset lifetime

`ResourceManager::scheduleAssetPreparation` returns an `AssetPreparation`.
An accepted batch with an empty completion handle requires no work. If the
job manager rejects any job, including the final dependency, the engine
discards the destination. Each accepted worker keeps the model storage alive
until it releases its references. Texture jobs capture the package path when
scheduled.

The owner thread reuses the pending batch on repeat requests.
`takePendingModelUploads` leaves the payload in place while workers are
running and refuses to transfer failed or rejected batches.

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

### Shutdown

The engine joins the render thread and discards any pending shader reload.
Workers finish their current pipeline without taking further replacements.
The engine drains accepted scene jobs before waiting for GPU work to finish.
The job manager stays alive until after
the device releases its borrowed reference. The same order applies when
startup stops partway through initialization.

`JobManager::shutdown` closes admission and drains accepted jobs, including
dependents. Concurrent callers wait for the same worker joins outside the
queue mutex. The owner must keep the manager alive until all callers return.
A worker cannot shut down its own manager.

See the [CPU checks for scene jobs](../engine/tests/render/README.md#scene-jobs-and-shutdown).

## Editor Play

The level menu processes left button presses and releases in order, even
when both arrive between updates. `Engine::windowToGamePosition` maps each
event into the embedded viewport. The menu takes at most one action per
update and reconciles the final button state to handle releases outside the
window.

Play starts from a copy of the edited scene. During Play, `getGameScene()`
and `getActiveSceneName()` refer to the simulation. A successful level change
replaces the simulation scene. Stopping Play clears the transition result,
discards any pending load, and restores the editor's exposure.

## Packaged games

Use **Scene > Package Project...** to include the startup level and every
reachable destination. See the [editor packaging guide](editor.md).

If staging fails, check the first asset error above the scene error. A missing
mesh or material is identified by its GUID and sub-ID. A missing texture also
names its material. An invalid environment reports the scene and environment
GUIDs. Restore or recook the referenced product before trying again.

After building the Deploy texture cooker, run the staging check from the
repository root.

~~~powershell
powershell.exe -NoProfile -File engine/tests/asset/check_binary_deploy.ps1
~~~

The check stages `test_pbr_material` in a private directory under
`engine/build/versioncheck`. It omits a mesh, a material, a texture and the
environment in separate copies. Each failure must identify the dependency and
preserve the hashes of `data/content.pak`, `config/settings.json` and
`config/input.json`. Finally, it stages the complete scene again.

## Source references

- [Public engine API](../engine/include/engine/engine.h)
- [Scene-change state machine](../engine/source/engine/source/engine.cpp)
- [Worker job API](../engine/include/engine/core/jobs/jobmanager.h)
- [Mesh and texture preparation jobs](../engine/source/scene/source/resourcemanager.cpp)
- [Model upload batch](../engine/source/render/source/rendermeshcache.cpp)
- [Showcase menu and loading overlay](../samples/borealshowcase/source/ui/loadingscreen.cpp)
