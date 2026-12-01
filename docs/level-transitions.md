# Runtime level transitions

Source baseline: `353e0e3`. This describes code behavior, not a measured latency guarantee.

## Game API

`Engine::run` accepts `GameUpdate`, a callback receiving `Engine&` and frame delta in seconds.
Call `requestSceneChange("next_level")` on the engine thread when a game event requires a transition. Do not issue the same request every frame.

| Result | Meaning |
|---|---|
| `kPending` | The request was accepted; the destination is not yet active. |
| `kInvalidName` | The name was rejected; the latest accepted request is preserved. |
| `kSucceeded` | The destination activated, or the requested level was already active. |
| `kLoadFailed` | Loading failed; the existing level remains active. |
| `kNone` | No result has been recorded yet. |

The immediate return is `kPending` or `kInvalidName`. Poll `getLastSceneChangeResult()` for the latest accepted level name and status. `getActiveSceneName()` reports the active level.
This is a latest-request interface, not a result history or a queue of transitions that must all activate.

## Preparation and activation

1. A worker job imports one scene at a time while the current scene remains active.
2. Material texture packing and mip preparation are scheduled as worker jobs with dependencies.
3. The engine thread prepares render resources. Model texture copies are submitted as one graphics-queue batch.
4. The engine polls the batch fence; the old scene remains active until upload completion.
5. Only a result matching the latest accepted request can activate. Older in-flight work is not necessarily cancelled immediately.

Requesting the active level succeeds without reloading it. Shutdown waits for outstanding worker work before releasing engine resources.
The job pool does not turn the whole engine into a parallel frame graph. GPU resource creation, upload submission and scene activation still involve the engine thread; transitions can still cause frame-time spikes.

## Packaged games

Include every destination level when packaging a project. A transition cannot load a level whose data and referenced assets were not staged.

## Source references

- [Public engine API](../engine/include/engine/engine.h)
- [Scene-change state machine](../engine/source/engine/source/engine.cpp)
- [Worker job API](../engine/include/engine/core/jobs/jobmanager.h)
- [Texture preparation jobs](../engine/source/scene/source/resourcemanager.cpp)
- [Texture upload batch](../engine/source/render/source/rendermeshcache.cpp)
