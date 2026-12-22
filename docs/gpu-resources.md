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
| Managed GPU buffer or texture | The [render device](../engine/include/engine/render/interface/renderdevice.h) owns a [GpuResourceManager](../engine/include/engine/render/interface/gpuresourcemanager.h). Its factories return move-only `UniqueBuffer` and `UniqueTexture` handles. The manager must outlive the handles. |
| Swap-chain back buffer | The [swap chain](../engine/include/engine/render/interface/swapchain.h) owns its back buffers separately. Reacquire the current buffer after resizing. |
| Command list | A pool on the corresponding queue owns the list. The recording caller borrows it until submission. |
| Descriptor table and upload allocation | The recording list tracks the table and the upload pages. Reuse depends on the queue fence for that submission. |

The [manager implementation](../engine/source/render/source/interface/gpuresourcemanager.cpp)
stores separately allocated objects in vectors of owning pointers. Vector
growth preserves the object addresses. Resetting a handle calls the private
release method immediately. Clear borrowed pointers and cached bindings when
replacing a resource. The buffer storage mutex protects collection updates.
It gives no guarantee about GPU completion or concurrent texture access.

## D3D12 memory allocation

The render device owns one [D3D12MA v3.3.1](https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator/releases/tag/v3.3.1)
allocator for its device and adapter. The render project builds the
unmodified source in [engine/third_party/d3d12ma](../engine/third_party/d3d12ma/LICENSE.txt).
D3D12MA chooses placement or dedicated allocation for DEFAULT, UPLOAD and
READBACK resources, including upload pages, timestamp data and picking.
DXGI supplies swap-chain buffers. Descriptor and query heaps use their
own native APIs.

[D3D12Resource](../engine/source/render/source/interface/d3d12/d3d12resource.hpp)
holds the native object together with its allocation. A command list that
retains an upload destination keeps both references through fence completion.
Release the extra native reference before the allocation. Drain deferred
releases and destroy command pools and the resource manager before
releasing the allocator.

New render and depth targets start in writable states. The direct queue
initializes them in submission order before their first tracked use,
including history textures first encountered through shader descriptors.
It transitions color targets to their expected shader-readable state.
This initialization excludes back buffers.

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

A [command batch](../engine/source/render/source/interface/d3d12/d3d12commandbatch.cpp)
keeps native lists, their recording owners and pending buffer states together.
The queue serializes execution and the following fence signal with submission.
CPU waits release the submission lock before blocking. After a wait, when
acquiring a list or collecting timings, the pool processes completed lists in
submission order. One fence sample gates timestamps, descriptor reclamation,
release of temporary resource references and list reuse. Upload pages remain
owned by their list and reset on the next recording.

## Resource state tracking

Each D3D12 command list owns a
[resource state tracker](../engine/source/render/source/interface/d3d12/d3d12resourcestatetracker.cpp).
It batches barriers and tracks local states while the list records.
Under the direct queue submission lock, the tracker compares the recorded
entry states with the latest submitted states and publishes the final states.
If initialization or corrections are needed, the queue inserts a prologue
immediately before the list. The prologue tracker initializes placed targets
before applying state corrections. Both lists retire on the same fence.

On direct command lists use `requireTextureState(texture, state)` or
`requireTextureStates(textures, state)` before the first access and whenever
the required state changes. The request covers all subresources. Equal
states emit no transition. Keep explicit UAV barriers for ordering UAV
accesses. Passes that sample depth leave it shader-readable. Each pass
that binds a writable depth stencil requests depth write before binding
or clearing it, including sky, translucency and editor overlays.

Use `requireBufferState(buffer, state)` on direct lists for DEFAULT buffers.
UPLOAD and READBACK buffers have fixed states. The queue remembers buffer
states across lists in one pending batch and forgets them at
`ExecuteCommandLists` because buffers decay to COMMON between executions.
The first tracked request takes a snapshot under the queue lock. Declare
the first use before any implicit promotion. The upload helper assumes
COMMON and records the resulting read bindings in the local tracker.

Texture and buffer transitions share an ordered batch with UAV barriers.
A batch flushes at 16 barriers, before another barrier on the same
resource, and before consuming commands, timestamps or closing the list.
Native interop must reacquire `getD3D12CommandList()` or call
`flushBarriers()` before issuing native work through a cached pointer.

Profile Stats > Advanced > Counters > Engine counters > RHI reports
per-frame totals from executed command lists.

- Texture and buffer transitions include explicit transitions and
  submission corrections. Skipped counts repeated tracked requests.
- Resource barrier batches counts native calls including mixed batches.
- UAV barriers counts individual ordering barriers.
- State corrections counts transitions inserted for stale initial states.

Native barriers recorded outside the RHI are excluded.

The D3D12 texture owns the state at the queue tail, initialized from the
native creation state or PRESENT for a swap-chain buffer. Each recording
list snapshots the first state and tracks its own transitions. At submission,
under the queue lock, the list publishes its final states in submission
order. If the first automatic request used a stale snapshot, the queue
inserts a correction list immediately before the recorded list. Both
retire on the same fence. The queue tail includes pending lists and says
nothing about completion or resource lifetime.

Explicit buffer and texture transitions on direct lists update local state too.
When the first transition is explicit the caller owns its before-state
and any earlier accesses. Native barriers outside the RHI bypass tracking.
Use explicit transitions and synchronization for individual subresources
and other queues. Restore the expected direct state before
handing a texture back from another queue.

## Deferred release

The [release queue](../engine/include/engine/render/interface/deferredreleasequeue.h)
belongs to the GPU resource manager. On the render thread, transfer an owner
with `retire(std::move(owner), last_use)` after submitting its final direct
command list. Zero means unused. Completed resources are
destroyed immediately. Others retain their original deleter until collection
at frame start or before target resize.

The editor retires the previous viewport texture after a successful resize.
ImGui waits for the frame slot before replacing its buffers and for all slots
before replacing the font atlas. RmlUi can release geometry and textures
during recording. The backend holds those owners until it knows the draw
fence and then transfers them to the release queue.

Each D3D12 upload page owns its buffer and unmaps it before destruction.
Allocation views borrow the mapped range until the command list is recycled.

[RenderMeshCache](../engine/source/render/source/rendermeshcache.cpp) holds
the shared terrain index buffer, per-chunk vertex buffers and foliage instance
buffer as `UniqueBuffer` handles. Meshes borrow the current buffers. Replacements
are staged before publication. Removing terrain retires every chunk and the
shared indices. Removing foliage retires its instance buffer. Replacement and
removal use the respective last-use fences supplied by the render scene.
Cache destruction retires any remaining buffers at the latest direct submission.

Depth pyramids also use explicit last-use fences. Frame
targets, editor viewport textures and replaced AO and TAA passes use the
latest direct submission, including UI work submitted after scene rendering.
An empty submission does not advance this fence. Pending work and independent
compute or copy queues require their own synchronization before retirement.

## Shared model resources

Each renderer keeps a [ResourceCache](../engine/source/render/source/resourcecache.hpp)
across level changes. The model path identifies a resident model. A render
`MeshHandle` points at one primitive and shares ownership of its model,
including vertex and index buffers, CPU geometry, LODs and material handles.
The scene mesh identifier remains independent of the GPU device.

Material `TextureHandle` instances share a GPU texture across model files.
The weak lookup uses dimensions, GPU format, byte count and hashes of the
two halves of the prepared mip chain. A cache hit skips allocation and
upload. Preparing the mip data can still cost CPU time. The cache assumes
assets at a given path stay unchanged during the renderer lifetime.

Each scene resource manager pins the models it prepares, including cache
hits. Editor and play clones that share the manager also share the pins.
Once the last scene using a manager goes away, the first subsequent frame
submission stamps its models with a conservative direct-queue fence. This
covers prior draws and level uploads even if activation was cancelled.
A model can still have other scene owners, mesh handles or terrain bindings.

At frame end, [RenderMeshCache](../engine/source/render/source/rendermeshcache.cpp)
checks local usage against the DXGI process budget at most every 250 ms.
At 90% or higher, [ResourceCache](../engine/source/render/source/resourcecache.cpp)
selects the unreferenced model with the oldest retirement fence. It releases
one model per check only if that fence has completed. Missing or zero budgets
disable eviction. This soft threshold cannot limit the active working set
or the peak during level uploads. Environment maps have a separate cache.
Each cached HDR path owns radiance, diffuse irradiance and prefiltered
specular textures. A single BRDF LUT belongs to the cache. Render frames
borrow these textures until renderer teardown, which waits for GPU use to
finish. Changing scenes does not evict individual HDR paths.

Shared material textures remain alive until their last handle is dropped.
A handle must never outlive its device. The renderer waits for the last
direct submission, including a standalone level upload, before teardown.

### Inspecting the cache

Open Profile Stats > Advanced > Memory > Resource Cache. Counts and sizes
refresh every 250 ms while the tab is open. Mark Baseline takes a fresh
snapshot and adds size changes for geometry, textures and the total.

Models count cached file entries, including terrain material files. Their
size sums vertex and index buffer descriptions, including uploaded LODs.
Textures count live unique mip chains by GPU format. The total describes
GPU payload bytes only. Allocation alignment, driver overhead, CPU geometry,
upload staging and environment textures are outside these numbers.

Hits, loads and evicted model counts accumulate over the renderer lifetime.
Reusing a model skips texture lookup, so a model hit does not add texture
hits. Reusing a texture while preparing a different model adds a texture
hit. Evicting a model releases only textures with no remaining handles.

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
binds the table. Each recording has a [command context](../engine/source/render/source/interface/d3d12/d3d12commandcontext.hpp)
with independent graphics and compute root bindings. Its
[descriptor context](../engine/source/render/source/interface/d3d12/d3d12descriptorcontext.cpp)
reuses identical ordered tables of texture and buffer views, including
mixed tables and typed UAV clears. Keys include view type, mip level and
structured buffer range. Rebinding a root signature does not invalidate
the table contents.

After execution, the queue associates each table with its submission fence.
The command list clears its table cache when it records that fence.
The [shader-visible heap](../engine/source/render/source/interface/d3d12/d3d12descriptorheap.cpp)
tracks retired ranges by queue. When the command list pool collects completed
lists, it reclaims that queue's ranges through the same completed fence without
waiting. A device idle wait also drains completed ranges. On allocation pressure the
[device](../engine/source/render/source/interface/d3d12/d3d12renderdevice.cpp)
checks completed direct and compute fences, reclaims eligible ranges and
retries. A copied descriptor does not extend the resource's lifetime.

If binding fails, the list marks the affected root table as failed and
guards draws or dispatches against using the incomplete binding. In a
development build, compare the requested range with both free space and
the largest contiguous range in the diagnostic. Open **Engine > Profile Stats > Advanced > Counters** to inspect descriptor usage and peaks. See
[Profile Stats](tools.md#profile-stats) for the available counters.

## Frame resource audit, 2026-12-21

Measured on an RTX 3070 Ti Laptop GPU in D3D12 Release x64. The working tree
included the FrameContext refactor on top of `f403d4e`. These measurements
isolate renderer allocation and teardown. No scene was loaded or drawn.

### Recreate test before scoped ownership

Keep one device alive and create a 1920 x 1080 deferred renderer three times.
Disable indirect diffuse, SSR, software specular, AO and postprocessing before
creation. On the first iteration, alternate 960 x 540 and 1920 x 1080 three
times. Wait for GPU completion before resize and teardown. Sample the local
DXGI usage and current descriptor counts after every step. Wait at least
320 ms between samples because the device caches memory statistics for 250 ms.

| State | Local usage (MiB) | RTV | DSV | CPU CBV/SRV/UAV |
|---|---:|---:|---:|---:|
| Device only | 17.18 | 0 | 0 | 0 |
| First renderer | 408.67 | 24 | 2 | 84 |
| Each resize to 540p | 138.55 | 24 | 2 | 84 |
| Each return to 1080p | 408.67 | 24 | 2 | 84 |
| First destruction | 206.25 | 11 | 1 | 12 |
| Second destruction | 395.25 | 22 | 2 | 24 |
| Third destruction | 584.25 | 33 | 3 | 36 |

Each additional destruction left 189 MiB and another 12 texture views in
the CPU shader resource heap. Resizing returned to the same steady state.
The test did not measure the transient peak while both sizes were allocated.

A second run created each pass separately on one fresh device. For each pass,
call `create`, stage a 1080p resize, apply it, sample, destroy the pass and
sample again. The following deltas compare consecutive post-destruction
samples, starting with the device-only sample.

| Pass | Retained resources | Local delta (MiB) | RTV / DSV |
|---|---|---:|---:|
| [SSGI](../engine/source/render/source/passes/lighting/diffuse/screenspaceglobalilluminationpass.cpp) | Raw, two indirect colors, two surface histories | 84.38 | 5 / 0 |
| [SSR](../engine/source/render/source/passes/lighting/specular/screenspacereflectionspass.cpp) | Hits and composite | 33.75 | 2 / 0 |
| [Deferred lighting](../engine/source/render/source/passes/lighting/direct/deferredlightingpass.cpp) | Specular IBL, specular response, SSGI source | 50.62 | 3 / 0 |
| [Directional shadows](../engine/source/render/source/passes/lighting/shadows/directionalshadowpass.cpp) | 2048 x 2048 atlas and visibility | 20.25 | 1 / 1 |

Before the fix, resize released the previous generation but pass destruction
left the last generation in the manager. This test provides no evidence of a
per-frame leak.

### Scoped ownership results

FrameResources owns nine size-dependent targets and three persistent
default textures through `UniqueTexture`. A successful resize retires the old
targets at the last submission fence and preserves the defaults. Reacquire
borrowed G-buffer views after resize.

Direct Lighting, GPU Mesh Culling and Shadow Draw Batch own their buffers
through `UniqueBuffer`. Frame-local buffers can grow once their slot fence
has completed. The shared mesh instance buffer can grow while earlier
frames are still running. Its previous allocation moves to the deferred
release queue with the last fence that used it.

Point Light Culling owns per-slot tile masks and optional statistics
readbacks. The lighting pass waits for the slot fence before reuse. Mask
growth preserves the previous buffer if allocation fails.

Forward Translucency owns per-slot lighting constants, draw templates,
materials and indirect arguments. It waits for the latest slot fence before
destroying these buffers.

Depth Pyramids owns separate textures for occlusion and screen-space
tracing. Each chain retires its texture at its own last submission fence.
Editor picking reuses the object ID target until the viewport size changes.

Point Shadows lazily creates depth cubemaps and keeps them for reuse until
the pass is destroyed. The pass waits for its last submission before its
texture owners release the maps. Frame outputs only borrow the maps.

NRD owns its inputs, filtered output and both texture pools through
`UniqueTexture`. Resize builds a replacement set before waiting for the
previous fence and swapping sets. Failed allocations discard only the new
set. NRD dispatch descriptors and consumers borrow the textures.

`RayBufferStorage` and `RayTracingResources` own buffers through `UniqueBuffer`.
Ray batches and scene bindings borrow the underlying objects. Compressing
a flat BVH moves its binary input into the temporary build set. The set
remains live through the build submission fence. A registered hierarchy is
unregistered with the tracer before the buffer owners are destroyed.

The Radeon Rays backend also spans multiple submissions. `D3D12WideBvh`,
`RadeonRaysStats` and `RadeonRaysResources` use `UniqueBuffer` for hierarchy,
counter, readback and scratch storage. Temporary and replaced buffers stay
in the backend retirement list until the next submission assigns a fence
and the direct queue completes it. The wide BVH releases its build readback
after reading the counts successfully.

Adaptive Ray Sampling and Diffuse Screen Trace allocate replacement
buffers before retiring the previous owners at the supplied fence. Hit
Lighting Cache and Sky Bounce Cache own their fixed-size buffers directly
through `UniqueBuffer`. The enclosing pass waits for its last GPU use
before destroying the caches.

Each Software GI trace path owns its output texture. Diffuse Sky owns the
irradiance and optional filter target. Each Ray Traced GI buffer set owns
two light and two surface history textures. A failed allocation destroys
the incomplete set without replacing the active history. Denoiser outputs
remain borrowed.

TAA owns two color and depth history pairs. FXAA owns its input texture.
Exposure owns the histogram and both adaptation textures. Its current
exposure pointer only selects which history texture to read.

Raster SSAO, compute SSAO, XeGTAO, SSGI, SSR, deferred lighting and
directional shadows use `UniqueTexture`
and `UniqueBuffer` for their managed allocations. The renderer waits for its
last submitted frame at teardown. Replacement targets go through the
deferred release queue. The handles alone do not track GPU completion.

Repeating the recreate test returned to 17.25 MiB after each of the three
destructions with zero live descriptors. The 1080p and 540p allocations
were unchanged. Each isolated pass returned to 17.18 MiB with zero live
descriptors. A failed resize with a non-square cubemap preserved the old
target and released all staged textures.

In a separate test, two successive scenes used the same renderer and
`cornell_box.glb` path. Only the first submitted a GPU upload. This checks
mesh reuse across scenes. It does not test CPU deduplication or texture
sharing between different model files.

### On-demand SSGI and SSR targets

Standalone SSGI allocates five RGBA16F textures together. Keep both history
pairs even with temporal filtering off because the filter binds their SRVs.
Hybrid diffuse uses the deferred source without those five targets. With
no indirect output, the indirect view falls back to black. Reflection hits
and composite color are independent. A hit preview can use just the hit
texture, while software-only specular uses just the composite target.
The screen depth hierarchy retires when neither trace needs it.

Release D3D12, RTX 3070 Ti Laptop GPU, 1920 x 1080 offscreen Cornell Box
with studio_sky.hdr and a fixed camera. Disable software GI, software
specular, ray-traced sky, AO and TAA. Use linear traces to isolate the
seven color targets. Run both, neither, SSGI, SSR, then reverse the order.
Check scheduled passes, wait for the GPU after each of six frames per
mode, collect retired resources and sample local process usage after
350 ms. The table uses the second half of each run after warm-up.

| Active screen passes | Before (MiB) | After (MiB) | Live RTVs after |
|---|---:|---:|---:|
| Both | 436.363 | 436.363 | 25 |
| SSR only | 436.363 | 351.988 | 20 |
| SSGI only | 436.363 | 402.613 | 23 |
| Neither | 436.363 | 318.238 | 18 |

These are steady-state measurements. In-flight generations can overlap
during a switch.

### On-demand deferred lighting outputs

The [lighting plan](../engine/source/render/source/passes/lighting/lightingplan.hpp) requests
SSGI Source for standalone SSGI and hybrid diffuse. The reflection MRT
variant writes Specular IBL and Specular Response together for SSR
composition, software specular and reflection source inspection. An SSR
hit preview alone needs neither. The two groups allocate independently
before receiver preparation and retire through the direct queue.

Repeating the same 1080p test with the screen-pass changes already enabled
gave the following process-local usage. The baseline is the previous
table's After column. Each additional RGBA16F target cost 16.875 MiB on
this device including allocation overhead.

| Active screen passes | Before (MiB) | After (MiB) | Saved (MiB) | Live RTVs after |
|---|---:|---:|---:|---:|
| Both | 436.363 | 436.363 | 0 | 25 |
| SSR only | 351.988 | 335.113 | 16.875 | 19 |
| SSGI only | 402.613 | 368.863 | 33.750 | 21 |
| Neither | 318.238 | 267.613 | 50.625 | 15 |

### G-buffer transition batches

The [G-buffer](../engine/source/render/source/passes/geometry/gbufferpass.cpp)
transitions seven color targets before clearing and after drawing. The
[D3D12 tracker](../engine/source/render/source/interface/d3d12/d3d12resourcestatetracker.cpp)
can batch these fourteen transitions with nearby barriers. Empty spans emit
no calls. The measurements below predate automatic mixed batching.

Offscreen Release, RTX 3070 Ti Laptop GPU, Cornell Box at 1920 x 1080 with
studio_sky.hdr, indirect diffuse, SSR, software specular, traced sky, AO and
TAA disabled. A temporary harness alternated individual and grouped calls
in ABBA order within one process, waiting for each frame's direct fence
before collecting its timestamps. Each prepass setting used 200 warm-up
frames and 2,000 measured frames per variant. Times are medians in
microseconds for the complete G-buffer scope, including command list
acquisition and submission on the CPU.

| Depth prepass | CPU individual | CPU grouped | GPU individual | GPU grouped |
|---|---:|---:|---:|---:|
| On | 22.00 | 21.95 | 70.656 | 70.656 |
| Off | 27.70 | 27.65 | 72.704 | 72.704 |

There was no consistent timing gain. Separate before and after binaries
produced byte-identical RGBA8 output with the prepass on, off and in the
clear-only case. D3D12 validation reported no warnings or errors for those
paths or the nine-target readback test.

### Priorities before a render graph

1. Measure peak memory during rapid viewport resizing and AO or TAA
   replacement. Multiple generations can coexist until the GPU catches up.
   Picking still waits for its readback fence.
2. Audit the mesh and environment caches separately with repeated scene
   switches. Measure the peak while
   both scenes are live and the steady state after budget-based eviction.

## Resize and shutdown

[Engine](../engine/source/engine/source/engine.cpp) waits for GPU work before
resizing the swap chain. [FrameTargetResize](../engine/source/render/source/frametargetresize.hpp)
stages replacements for `UniqueTexture` owners. The owners must stay at
stable addresses until the batch is applied. If allocation fails, it releases the staged
textures on destruction and leaves the original set intact. A successful
`apply()` retires the previous textures and installs the new ones.
The [D3D12 swap chain](../engine/source/render/source/interface/d3d12/d3d12swapchain.cpp)
drops its back-buffer references before `ResizeBuffers` and obtains fresh
buffers afterward.

On shutdown the engine stops its job manager and waits for the GPU. The
D3D12 device waits again and drains deferred owners while the resource
manager is live. It then releases pipeline states, queues and their
lists, managed resources, descriptor heaps and the native device. The debug
path can report live DXGI objects at teardown.

When changing this code, run the [render checks](../engine/tests/render/README.md)
and inspect resize, repeated level changes and shutdown with the debug layer.
For the original design rationale see the
[ownership decision](../agent/decisions/003-resource-ownership.md).
