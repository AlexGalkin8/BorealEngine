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

### GPU Memory Breakdown

Open **Profile Stats > Advanced > Memory** to inspect live DEFAULT allocations.
The table refreshes every 250 ms while the tab is visible. Expand a subsystem
or search for a resource name. Groups and resources are ordered by size.
Mark Baseline tracks changes per subsystem, including groups that fall to zero.
Search filters the rows and keeps full group totals.

**At peak** shows the membership of the first highest combined DEFAULT
allocation total since startup or **Reset Peaks**. The manager counts changes
as resources enter and leave its registry, even between UI samples. It retains
metadata for released peak members and reconstructs the remaining set by
registration serial. It never retains a GPU owner for diagnostics.
**Peak MiB** is the independent maximum of each subsystem. Do not sum these
values. Reset starts at live usage and leaves Mark Baseline intact.

Names and retirement fences are resolved at inspection or destruction.
F numbers identify known direct queue retirement fences, which can be
assigned after the peak. A blank field does not imply the GPU was idle.
The last submission shown in the peak tooltip is context, not a last-use
fence for every allocation. Released is relative to the latest live sample.

Pass the owning `EGpuMemoryGroup` at resource creation. Shared resources count
once and deferred releases remain visible until destruction. Resource IDs
distinguish repeated names. The allocator gap compares live D3D12MA DEFAULT
bytes with the resource snapshot. Concurrent changes or allocations outside
the registry can cause a difference. Free block space, UPLOAD and READBACK
are reported separately. DXGI usage also includes memory outside D3D12MA.

## From recording to completion

1. Call `acquireCommandList(type, name)`. The [queue's pool](../engine/source/render/source/interface/d3d12/d3d12commandlistpool.cpp)
   can reuse a list after its submission fence completes. Otherwise it
   creates another list.
2. Record commands, including the necessary resource transitions. Call
   `submitCommandList` to close the list and append it to the queue's
   pending batch. Resources are still in use at this point.
3. Call `executeCommandLists(type)` to submit the pending batch and signal
   the [queue fence](../engine/source/render/source/interface/d3d12/d3d12commandqueue.cpp).
   Keep the returned `QueueFence` with its queue identity. A zero value
   means no work and `kInvalidFenceValue` indicates failure. Call `valid()`
   when a submitted batch is required. Values on different queues are unrelated.
4. Use `waitQueue(consumer, producerFence)` before executing dependent lists.
   It enqueues a GPU wait and signals the consumer under its submission lock.
   This returns a consumer fence covering the dependency. An empty producer
   returns an empty point. A same-queue wait returns its input. A future or
   failed producer returns failure. Only use points from the same device.
   `signalQueue(type)` inserts a signal without submitting pending lists.
   Queue waits also leave pending lists untouched. A wait orders work but
   does not transition resources between states.
5. Poll `isFenceComplete(point)` or call `waitForFence(point)` for a CPU wait.
   Empty points complete immediately. For Direct-only frame ownership,
   `executeDirectCommandLists()` returns a scalar for the existing retirement
   API. Cross-queue uploads join Direct before returning a retirement value.
   Before release, account for every queue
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
Each queue merges lists into its own pending batch. A correction prologue
before a list fixes stale entry assumptions within that batch. Only
executeCommandLists publishes the final states. Execute producers before
consumers, even when lists are recorded or queued in the opposite order.

The device serializes the dependency check, GPU submission and publication.
Each tracked resource has one last-use fence. The consumer waits on the
largest required value per foreign queue, including read/read dependencies.
Disjoint batches do not require a GPU wait. This conservative whole-resource
policy leaves concurrent readers and subresource tracking for later.
A separate Direct prologue initializes placed targets and reconciles stale
texture entries for Compute or Copy without flushing pending graphics work.
Compute maps shader reads to NON_PIXEL_SHADER_RESOURCE. Copy acquires textures
in COMMON and they decay to COMMON after execution. Join outstanding work on
Direct before frame retirement. Native accesses without a declared use still
need explicit synchronization.

On Direct, Compute and Copy lists use `requireTextureState(texture, state)` or
`requireTextureStates(textures, state)` before the first access and whenever
the required state changes. The request covers all subresources. Equal
states emit no transition. Keep explicit UAV barriers for ordering UAV
accesses. Passes that sample depth leave it shader-readable. Each pass
that binds a writable depth stencil requests depth write before binding
or clearing it, including sky, translucency and editor overlays.

Use `requireBufferState(buffer, state)` for DEFAULT buffers on all queues.
UPLOAD and READBACK buffers have fixed states. The queue remembers buffer
states across lists in one pending batch and forgets them at
`ExecuteCommandLists` because buffers decay to COMMON between executions.
The first tracked request takes a snapshot under the queue lock. Declare
the first use before any implicit promotion. The upload helper requests COPY_DEST
and records the resulting Direct read bindings in the local tracker.

Texture and buffer transitions share an ordered batch with UAV barriers.
A batch flushes at 16 barriers, before another barrier on the same
resource, and before consuming commands, timestamps or closing the list.
Native interop must reacquire `getD3D12CommandList()` or call
`flushBarriers()` before issuing native work through a cached pointer.

Profile Stats > Advanced > Counters > Engine counters > Render Device reports
per-frame totals from executed command lists.

- Texture and buffer transitions include explicit transitions and
  submission corrections. Skipped counts repeated tracked requests.
- Resource barrier batches counts native calls including mixed batches.
- UAV barriers counts individual ordering barriers.
- State corrections counts transitions inserted for stale initial states.

Native barriers recorded outside the render device are excluded.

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
and any earlier accesses. Native barriers outside the render device bypass tracking.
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

D3D12 maps each CPU-writable UPLOAD buffer once during creation. A failed
map rejects the buffer before any caller can publish it. The buffer owns
the mapping until destruction. Upload pages borrow this address and their
allocation views expire when the command list is recycled.

When D3D12MA allocation or UPLOAD mapping fails on a live device, the
diagnostic records the operation, heap type, resource description, HRESULT
and local and non-local usage and budgets in MiB. The device reports at
most one `E_OUTOFMEMORY` per second on this path. This limit only affects
logging. A temporary allocation failure still allows subsequent requests.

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
records new static vertex and index buffers on Copy and material textures on
Direct. Direct waits on the Copy fence on the GPU and signals its own fence.
Copy destinations start in Common, decay to Common after execution and
promote on first read. A direct retry still uses explicit buffer transitions.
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
offset and size for the current recording. When the queue collects the completed
fence, each Direct or Compute list retains at most one shader-readable 256 KiB
page. Copy lists release all pages. This bounds idle memory even if a different
list records each BLAS build. Batched texture pages start at 4 MiB and grow
toward 128 MiB. A single larger upload can require a larger page.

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

### Ownership after the Render Graph migration

| Lifetime | Owner | Examples |
| --- | --- | --- |
| Renderer | FrameResources | White, black and black cube defaults |
| Direct queue | TransientResourcePool | Depth, G-buffer, HDR, depth pyramids, AO, shadow maps, light masks, ray batches, SSR, histogram, FXAA input and picking IDs |
| Across frames | Passes and scene caches | TAA, SSGI, software GI histories, exposure pair, mesh data and lighting caches |
| External | Caller | Swap-chain or viewport target |

[FrameGraph](../engine/source/render/source/rendergraph/framegraph.cpp) declares
the attachments. FrameResources borrows their bindings for the current graph.
Reacquire views each recording. Never retain a transient pointer in a history.
An exported handle prevents reuse before a late consumer such as picking.

The frame binds one compiled plan directly into the owning pool. Allocation
failure cancels the entire unsubmitted reservation before another attempt
without FXAA. A submitted batch passes its fence to the pool. GPU-only
resources may be reused in queue order. CPU-visible storage requires
completion. On resize the pool retires old entries using their last-use
fences. A recording that ran only CPU groups or skipped every GPU pass
can finish with a zero fence. After an actual command list submission,
a missing fence keeps the resources reserved. The release queue and
resource manager outlive these owners.

Mesh culling, direct lighting, point light statistics, shadow drawing and
forward translucency keep persistent or per-slot uploads, templates and
readbacks. Slot owners check their fences before CPU reuse. Replacing shared
mesh instance data retires the old buffer against its last submission.

TAA allocates two color and two depth textures together on the first frame that
needs them, before applying camera jitter. Allocation failure skips jitter and
TAA for that frame. A depth preview invalidates the samples but keeps the storage.
Disabling TAA, G-buffer or postprocessing, or selecting FXAA, retires the textures
at the last submission fence. Changing an inactive TAA implementation allocates
no history.

The [offscreen lifetime check](../engine/tests/render/README.md#pass-lifetime-check)
on an RTX 3070 Ti Laptop reported 50.625 MiB at 1920 × 1080, 5.625 MiB at 640 × 360
and zero after switching to FXAA and collecting completed releases. These totals
cover the four named allocations. The allocator may retain heap blocks for reuse.

NRD owns its inputs, filtered output and both texture pools through
`UniqueTexture`. Resize builds a replacement set and retires the previous
one through the device release queue at its last use. Failed allocations
discard only the new set. Each signal and method tracks submitted frames
independently. After 30 unused submissions, release its textures and
invalidate history. Retain the NRD instance and pipeline states.
NRD dispatch descriptors and consumers borrow the textures.

The ray-tracing scene keeps persistent geometry in move-only buffer owners.
Ray batches and scene bindings borrow the underlying objects. Compressing
a flat BVH moves its binary input into the temporary build set. The set
remains live through the build submission fence. A registered hierarchy is
unregistered with the tracer before the buffer owners are destroyed.

The Radeon Rays backend also spans multiple submissions. `D3D12WideBvh`,
`RadeonRaysStats` and `RadeonRaysResources` use `UniqueBuffer` for hierarchy,
counter, readback and scratch storage. Temporary and replaced buffers stay
in a local `SubmissionRetirement` queue until the next submission assigns a fence
and the direct queue completes it. The wide BVH releases its build readback
after reading the counts successfully.

The graph assigns adaptive sampling, screen trace and bounce scratch to
transient slots. The lighting caches retain their own buffers. Ray-traced GI
keeps its light and surface histories across frames. Denoiser outputs are
borrowed. Deferred release still requires a submission fence.

### Historical scoped ownership measurements

The following measurements predate the frame graph migration. See the
[frame graph checks](rendering.md#frame-graph-validation) for the newer
allocation plan.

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

### Resource lifetime audit, 2026-12-22

Revision `c66784a`, Release x64, RTX 3070 Ti Laptop GPU. An offscreen
D3D12 harness used `renderViewport` with Showcase assets, default render
settings, a 1920 x 1080 RGBA8 output and warm disk caches. It omitted the
editor shell and swap chain. A test-only resource manager hook sampled
D3D12MA after successful buffer and texture creation. DXGI local process
usage was sampled at those boundaries and on a background thread requesting
1 ms sleeps. The normal 250 ms budget cache would miss short peaks.
These are observed high-water marks, not timing measurements.

All values are MiB. Live and peak count DEFAULT allocations. DXGI includes
reserved space and other local process allocations. Peaks in the two columns
can occur at different times. UPLOAD is separate. At each scene change the
old scene stayed alive until the new upload fence completed. After the first
frame, render five more frames, wait for idle, collect and wait 350 ms.
Repeat with three more frames to allow delayed BLAS compaction and retirement.

| Operation | Live before | Peak | Live after | DXGI peak | DXGI after |
|---|---:|---:|---:|---:|---:|
| First Intel Sponza load | 230.9 | 5198.8 | 4425.5 | 5328.3 | 4615.1 |
| Four 1080p to 540p round trips | 4425.5 | 4525.2 | 4425.5 | 4871.2 | 4807.2 |
| Three combined AO and AA cycles with traced sky | 4425.5 | 4476.1 | 4425.5 | 4807.3 | 4807.3 |
| Disable and restore GI and reflections three times | 4425.5 | 4575.3 | 4575.3 | 4935.3 | 4935.3 |
| Sponza to Village after pass tests | 4575.3 | 5450.7 | 4757.1 | 5557.9 | 4869.4 |
| Village to Sponza after pass tests | 4757.1 | 5990.2 | 5076.7 | 6091.8 | 5192.8 |
| Control, Sponza to Village without pass tests | 4425.5 | 5300.9 | 4607.2 | 5429.5 | 4741.0 |
| Control, Village to Sponza without pass tests | 4607.2 | 5840.4 | 4926.9 | 5963.5 | 5064.4 |

**Resize.** Allocate the new viewport target, call `resize`, retire the old
target and draw one frame per size without explicit GPU waits. After five
more frames and collection, 1071 live allocations remained, equal to the
baseline. Reserved DEFAULT blocks grew from 4524.3 to 4716.3 MiB.

**Passes.** Cycle raster SSAO with raster TAA, compute SSAO with compute
TAA, then XeGTAO with FXAA. The Final view reports no AO consumer while
traced sky is active. Repeat AO and AA independently twice with GI and
reflections disabled. Check pass status after rendering and collect after
four frames. Raster and compute SSAO both settled at 4337.7 MiB. XeGTAO
with NRD RELAX settled at 4507.8 MiB. Changing the TAA implementation
temporarily added 50.6 MiB and returned to 4507.8 MiB.

The first active XeGTAO draw raised live usage from 4358.0 to 4507.8 MiB.
Restoring traced sky skipped AO but retained that 149.8 MiB difference
(15 allocations) in both scenes versus the control. The AO skip path
invalidates history and keeps the denoiser. Subsequent GI and reflection
toggles changed live usage by only 67.5 MiB. No per-cycle growth was observed.

**Scene changes.** Both runs repeated the round trip twice with identical
settled DEFAULT sizes and counts per destination. The model cache grew
from one model and 72 textures to two models and 243 textures. Payload
grew from 1285.1 to 1738.3 MiB, with three cache hits, two loads and zero
evictions. Initial Sponza UPLOAD peaked at 1453.8 MiB. The second return
used cached models but still rebuilt the BVH. At the Sponza peak, live
allocations exceeded the settled value by 913.5 MiB. The log shows a
269196528-byte BLAS arena compacted to 191143104 bytes. The old and new
arenas overlap, accounting for only part of the spike. After renderer
destruction and collection, both runs reported zero live DEFAULT allocations.

### Transition peak attribution, 2026-12-22

A second offscreen Release run used the Memory panel and reset peaks before
each load. On the return from Village to Intel Sponza, 1537 registered DEFAULT
allocations peaked at 5841.98 MiB. After collection 1515 remained at 4928.48
MiB. Matching IDs accounted for all 22 released allocations and no replacements.
The UI test uses additional output resources compared with the earlier audit.

| Peak-only BVH resources | Count | MiB | Recorded retirement fence |
|---|---:|---:|---|
| RayTemporaryBinaryBLAS | 1 | 456.4375 | 46 |
| Other build inputs, scratch and wide build helpers | 8 | 60.0625 | 46 |
| Previous scene buffers | 7 | 94 | 46 |
| Previous hierarchy owned by the TLAS backend | 4 | 46.1875 | Released with the scene, no individual tag |
| RadeonSharedWideBLAS and RadeonSharedBLASOffsets | 2 | 256.8125 | 49 |
| Total | 22 | 913.5 | |

Fence numbers refer to this run only. The peak followed direct submission 48.
Check completion of fence 46 before compacting, without introducing a CPU wait.
An earlier submission number alone does not prove GPU completion.

### Resource lifetime changes after the audit

Previously the BLAS trace path could read completed wide-node counts in
the middle of a frame before collecting temporary buffers. Poll the counts
only at submission. The backend and the scene collect completed build
owners during the same submission, before the next compact allocation.
This can delay compaction by a frame. It adds no CPU wait. The build itself
still needs the previous scene, build inputs and uncompressed arena.

Use `DeferredReleaseQueue` for replacements whose last use has already
been submitted. Use `SubmissionRetirement` for pending work that has no
fence yet. Each queue of pending owners is local to its tracing context.
Zero submissions do not release pending entries. Resizing ray batches,
GI buffer sets, sky targets and NRD pools now retires old generations
without waiting for the previous direct fence on the CPU.

Release x64, 1920x1080, same offscreen route and reset per load. Values
are MiB of registered DEFAULT allocations. These are allocation peaks,
not reserved block sizes or total DXGI usage.

| Operation | Peak before | Peak after | Reduction | Settled after |
|---|---:|---:|---:|---:|
| Initial Intel Sponza | 5200.41 | 4828.04 | 372.38 | 4237.10 |
| Sponza to Village | 5302.55 | 5066.48 | 236.06 | 4418.86 |
| Village to Sponza | 5841.98 | 5469.61 | 372.38 | 4738.48 |

On return, separating compaction from build retirement removed 182.375 MiB
from the peak. The peak moved to the first frame, so the reduction is less
than the full size of the retired build resources. Lazy ray batches saved
another 190 MiB. No ray counts, shader code or resolution settings changed.

The six-frame return to Sponza took 1213 ms before and 1264 ms after in
single runs. This includes CPU recording, lazy setup, the first-frame
allocation snapshot and a GPU drain. Concurrent build activity affected the
runs. These values are not GPU timings and do not establish a speedup.

### Persistent ray allocation audit

The default Sponza view dropped from 42 allocations (1689 MiB) to 38
(1499 MiB) in Ray tracing (shared). BVH and denoiser pools are separate.

| Live resource family | MiB |
|---|---:|
| Radeon Rays scratch, 2073600 rays at 256 bytes each | 506.25 |
| Ray compaction, indices and count | 103 |
| Three ray and closest-hit pairs in use | 285 |
| Sky bounce cache | 40 |
| Two sets of shadow rays, hit masks, CSM results, radiance and bounce paths | 332.625 |
| Specular weights and cached hit lighting | 63.375 |
| Two outputs and eight history textures | 168.75 |

Allocate local primary storage only for samples outside the shared range.
Allocate bounce pairs only when traversal reaches the corresponding slot.
A successful terminal sky cache dispatch uses the shadow batch. A cache
miss can still allocate a full pair. Retire unused batches after 30 submitted
frames. After 30 frames at half capacity or less, try a smaller allocation on
the next use and keep the old one on failure. Traversal scratch stays sized
for the full stack. Lowering it without changing indexing would be unsafe.

The separate settings test disabled Sky Bounce Cache, switched to two rays
and three bounces with RELAX, enabled paired primary rays at half resolution,
then resized to 960x540 and back to 1920x1080. After restoring defaults and
33 frames, the original 1069 allocations and 4442923008 bytes were restored.
The sky resampling texture is retired when the trace size matches the output.

### Budget pressure and inactivity checks

The resource manager smoke test uses real buffers with a synthetic 100 MiB
budget. One byte below 90% retains both models. At 90% and 91% each trim
drops one eligible model. A missing budget, pinned models, shared texture
owners and incomplete fences are tested separately. With an HDR input,
the environment cache retains its three maps and BRDF LUT across model
evictions. This does not simulate OS paging or a physical VRAM shortage.

The AO preview test returns to Final with traced sky. Three inactive frames
keep the XeGTAO RELAX pool. After 33 frames and collection, 15 allocations
(149.82 MiB) are gone. Reopening the preview recreates them.
One 1080p run measured 25.72 ms for first use, 6.91 ms for a warm reopen,
and 7.96 ms after pool retirement. These are single frame wall times
through GPU idle, including other passes, not isolated denoiser timings.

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

On shutdown the engine joins the render thread, discards unclaimed shader
replacements and waits for active compilers. It then drains the job manager
and waits for the GPU. The D3D12 device waits again and drains deferred
owners while the resource manager is live. It then releases pipeline states,
queues and their lists, managed resources, descriptor heaps and the native
device. The debug path can report live DXGI objects at teardown.

When changing this code, run the [render checks](../engine/tests/render/README.md)
and inspect resize, repeated level changes and shutdown with the debug layer.
For the original design rationale see the
[ownership decision](../agent/decisions/003-resource-ownership.md).
