# GPU resources and descriptors

A render pass must keep three things valid until the GPU finishes the work
that uses them. These are the resource, its shader-visible descriptors and
any upload memory the commands read. The D3D12 command list and queue manage
the last two for ordinary bindings. The caller must arrange safe release of
the resource itself.

## Who owns what

| Object | Owner and lifetime |
|---|---|
| CPU model data | The scene resource manager caches imported models. [RenderMeshCache](../engine/source/render/source/rendermeshcache.cpp) prepares and reuses their GPU data. |
| Managed GPU buffer or texture | The [render device](../engine/include/engine/render/interface/renderdevice.h) owns a [GpuResourceManager](../engine/include/engine/render/interface/gpuresourcemanager.h). Successful creation returns a borrowed pointer. It stays valid until explicit release or manager destruction. |
| Swap-chain back buffer | The [swap chain](../engine/include/engine/render/interface/swapchain.h) owns its back buffers separately. Reacquire the current buffer after resizing. |
| Command list | A pool on the corresponding queue owns the list. The recording caller borrows it until submission. |
| Descriptor table and upload allocation | The recording list tracks the table and the upload pages. Reuse depends on the queue fence for that submission. |

The [manager implementation](../engine/source/render/source/interface/gpuresourcemanager.cpp)
stores separately allocated objects in vectors of owning pointers. Vector
growth preserves the object addresses. `releaseBuffer` and `releaseTexture`
erase the owner immediately. Clear borrowed pointers and cached bindings when
replacing a resource. The buffer storage mutex protects collection updates.
It gives no guarantee about GPU completion or concurrent texture access.

## From recording to completion

1. Call `acquireCommandList(type, name)`. The [queue's pool](../engine/source/render/source/interface/d3d12/d3d12commandlistpool.cpp)
   can reuse a list after its submission fence completes. Otherwise it
   creates another list.
2. Record commands, including the necessary resource transitions. Call
   `submitCommandList` to close the list and append it to the queue's
   pending batch. Resources are still in use at this point.
3. Call `executeCommandLists(type)` to submit the pending batch and signal
   the [queue fence](../engine/source/render/source/interface/d3d12/d3d12commandqueue.cpp).
   An empty batch returns zero. Save the returned fence with the queue
   that produced it. Fence values from different queues are independent.
4. For direct work, poll `isDirectQueueComplete(value)` or call
   `waitForDirectQueue(value)`. Before release, account for every queue
   that used the resource and every recorded list that still references it.
   `waitGpuIdle()` waits for submitted direct, compute and copy work.
   Pending lists still need to be executed or discarded safely.

For example, the [deferred renderer](../engine/source/render/source/deferredrenderer.cpp)
records the last direct submission that drew terrain or foliage. When a
terrain vertex buffer or foliage instance buffer changes, the mesh cache
keeps the old buffer with that fence. A later collection releases it once
the direct queue has finished.

## Uploads and level changes

[RenderMeshCache::prepareModels](../engine/source/render/source/rendermeshcache.cpp)
batches pending geometry and material uploads on a direct command list.
It returns an upload fence, or zero when there is no batch to wait for.
The [level transition](level-transitions.md#preparation-and-activation)
can keep the old scene active while the upload is in flight.

[D3D12Texture::uploadPixels](../engine/source/render/source/interface/d3d12/d3d12texture.cpp)
records into a supplied direct list when batching. Without a supplied list
it submits its own upload and waits for the direct queue. The upload path
retains the native destination needed for the copy. Other uses of the
texture and its views still require lifetime tracking.

The [upload allocator](../engine/source/render/source/interface/d3d12/d3d12uploadallocator.cpp)
suballocates mapped pages with power-of-two alignment. Use the returned
offset and size for the current recording. Reset happens on safe list reuse
and keeps pages up to 256 KiB. Batched texture pages start at 4 MiB and
grow toward 128 MiB. A single larger upload can require a larger page.

## Descriptor tables

Resource views have CPU descriptors in the appropriate RTV, DSV or
CBV/SRV/UAV heap. Their handles depend on the owning view. For shader access,
[`setDescriptorSet`](../engine/source/render/source/interface/d3d12/d3d12commandlist.cpp)
copies descriptors into a contiguous range in the shader-visible heap and
binds the table. The list can reuse eligible texture SRV tables within a
recording.

After execution, the queue associates each table with its submission fence.
The command list clears its table cache when it records that fence.
The [shader-visible heap](../engine/source/render/source/interface/d3d12/d3d12descriptorheap.cpp)
tracks retired ranges by queue. On allocation pressure the
[device](../engine/source/render/source/interface/d3d12/d3d12renderdevice.cpp)
checks completed direct and compute fences, reclaims eligible ranges and
retries. A copied descriptor does not extend the resource's lifetime.

If binding fails, the list marks the affected root table as failed and
guards draws or dispatches against using the incomplete binding. In a
development build, compare the requested range with both free space and
the largest contiguous range in the diagnostic. Open **Engine > Profile Stats > Advanced > Counters** to inspect descriptor usage and peaks. See
[Profile Stats](tools.md#profile-stats) for the available counters.

## Resize and shutdown

[Engine](../engine/source/engine/source/engine.cpp) waits for GPU work before
resizing active targets. [FrameTargetResize](../engine/source/render/source/frametargetresize.hpp)
stages replacement textures. If allocation fails, it releases the staged
textures on destruction and leaves the original set intact. A successful
`apply()` releases the old textures immediately and installs the new ones.
The [D3D12 swap chain](../engine/source/render/source/interface/d3d12/d3d12swapchain.cpp)
drops its back-buffer references before `ResizeBuffers` and obtains fresh
buffers afterward.

On shutdown the engine stops its job manager and waits for the GPU. The
D3D12 device waits again, then releases pipeline states, queues and their
lists, managed resources, descriptor heaps and the native device. The debug
path can report live DXGI objects at teardown.

When changing this code, run the [render checks](../engine/tests/render/README.md)
and inspect resize, repeated level changes and shutdown with the debug layer.
For the original design rationale see the
[ownership decision](../agent/decisions/003-resource-ownership.md).
