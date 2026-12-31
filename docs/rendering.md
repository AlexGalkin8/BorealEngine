# Rendering a frame

The runtime and editor use the same Direct3D 12 deferred renderer. In the
standalone sample, press **F1** and open **Render → Render Graph** to see which
passes ran, why others were skipped, and which textures they produced.

## Shader sources

Use forward slashes in shader names. The [source resolver](../engine/source/render/source/shadersourceresolver.cpp)
maps each logical root once per compiler. A request for `lighting/direct/deferred_lighting`
is equivalent to `engine:/lighting/direct/deferred_lighting.hlsl`.

| Root | Debug and Release | Deploy |
| --- | --- | --- |
| `engine:/` | `shaders` beside the executable, otherwise [engine/shaders](../engine/shaders/) found by walking its ancestors | Embedded DXIL by default, staged sources for project includes or the runtime opt-out |
| `project:/` | `shaders` under the project data root, usually `data/shaders` | `project-shaders` beside the executable |
| `vendor:/` | `shader-includes` beside the executable | Same, when staged by the SDK |

For example, request `project:/effects/glow` to compile `data/shaders/effects/glow.hlsl`.
Include extensions are required. DXC searches quoted includes relative to the including
file and its include chain, then the project root for project entries, then engine and vendor.
Use `#include "engine:/shared/types.hlsli"` to select the engine copy explicitly when
names collide. Absolute disk paths and paths escaping the selected root are invalid.

Manual reload compares content fingerprints, including missing candidates ahead of a
successful match. Creating a nearer header can therefore change the selected source.
Failed batches keep the active pipelines and retry on the next reload request.

| Directory | Contents |
| --- | --- |
| `common/` | Shared math, sampling, transforms and screen-space utilities |
| `geometry/`, `terrain/`, `foliage/` | Mesh processing, culling, depth and G-buffer outputs |
| `lighting/` | Shared lighting models, sky, direct light, shadows, ambient occlusion, diffuse, specular and denoising |
| `lighting/indirect/` | Ray generation, hit shading and caches shared by diffuse and specular |
| `raytracing/` | Ray data, sorting, compaction, BVH construction and traversal |
| `translucency/`, `postprocess/` | Blending, exposure, anti-aliasing and final output |
| `ui/`, `editor/`, `debug/` | UI, viewport grid and previews |
| `xegtao/` | Vendored headers and license |

When moving a shader, update its registry entries, pipeline requests, includes and
both the engine and Showcase solution folders. The [staging target](../engine/applicationdeploy.targets)
keeps relative subdirectories when source files are needed.
ImGui and RmlUi share the [textured UI shader](../engine/shaders/ui/textured.hlsl).
For hot reload, edit the active source tree. A staged shaders directory
next to the executable takes precedence over the development checkout.

### Shader permutations

The [permutation registry](../engine/source/render/source/shaderpermutation.cpp)
describes the supported combinations shared by the passes and the offline tool.
The registry covers all 66 engine HLSL files. The complete set has 246 stage
variants (46 vertex, 42 pixel and 158 compute). Register each new source with
the combinations its pass actually requests. The generator checks source
coverage, and the CPU test verifies IDs and define normalization.

Batched draws always use GPU instances. Mask and reconstruction share a single
variant each across diffuse and specular. Depth mode, winding and culling stay
in the PSO. Terrain uses a separate shader.

Wide BVH construction specializes leaf capacity for 1, 2, 4 and 8 triangles.
Traversal specializes only the single-triangle case. All larger leaves use
one clustered kernel per query and dispatch type, with the triangle count
encoded in the node. Only kernels that write build statistics get a stats variant.

The pipeline manager sorts defines by name and collapses identical duplicates
before PSO lookup. Conflicts fail the request. The renderer rejects unknown engine sources,
entry points, profiles and define combinations before compilation or lookup.
Project and vendor roots remain open to independent shader definitions. NRD bypasses compilation with its own compute bytecode.
The stage ID hashes the logical source, entry, profile and normalized defines.
It identifies a variant only. The [runtime cache](#runtime-dxil-cache) also checks source
dependencies, compiler identity and flags.

#### ShaderMake build

In a Visual Studio developer shell, run

```powershell
msbuild samples/borealshowcase/BorealShowcase.slnx /m /p:Configuration=Deploy /p:Platform=x64
```

The [build target](../engine/tools/shadermake/shadermake.targets) requires
CMake 3.30 or newer with support for the installed Visual Studio generator,
Git and Windows SDK DXC. CMake fetches a pinned [ShaderMake](https://github.com/NVIDIA-RTX/ShaderMake/tree/d7550f0fc69e724461eafbb0462467f2bec1b708)
revision on first use. For an offline build set `BorealShaderMakeSource` to an
absolute path to that checkout before configuring the tool. Set `BorealShaderDxc`
to override the SDK executable.

Inspect `engine/build/obj/render/x64/Deploy/shadermake/permutations.cfg` for all
registered jobs and IDs. Each Deploy build compiles the full list to detect
changes in include precedence. The packer validates all outputs and embeds
213 stage IDs in the render library. The registry marks the other 33 as
development-only for the editor, previews, debug output and GPU instrumentation.
IDs with byte-identical DXIL share one array. The exact number of arrays depends
on compiler output. The packer reports the array count and total payload bytes.
ShaderMake adds native 16-bit type support at SM 6.6. Check shader layouts and
instructions before adding a shader that uses minimum-precision types.

Deploy looks up engine stages by virtual name and permutation ID without
reading HLSL. A missing embedded stage is an error. Debug and Release use
the same registry with runtime DXC and manual reload. ShaderMake strips
reflection from Deploy DXIL. The runtime compiler also strips reflection
in Deploy, including project shaders. The development inspector uses it
in profiling builds.

For a Deploy comparison set `/p:BorealUseShaderMake=false` consistently
for the solution to stage engine sources and use runtime DXC. The fallback
omits editor and debug entry points and `raytracing/ray_trace_stats.hlsl`.
It keeps shared headers and rejects development-only engine variants even
when a stale source file is present.

The offline list covers engine-relative includes. Projects with their own
HLSL retain the runtime compiler and staged engine .hlsli includes. Radeon Rays
uses its own kernels and DXC runtime. Keep the vendor files in the package.
Use a fresh output directory to check packaging, since existing staged
source trees from older builds are preserved. The staging step warns if
engine HLSL entry points remain. Visual Studio delegates cooked Deploy
up-to-date checks to MSBuild so an include-only edit reaches ShaderMake.
Omitting BorealShaderMakeSource clears any previous local checkout override.

### Runtime DXIL cache

The [D3D12 shader cache](../engine/source/render/source/interface/d3d12/d3d12shadercache.cpp)
is enabled by default for source compilations. A cache hit skips DXC. The driver
still creates the PSO. Embedded ShaderMake variants and SDK bytecode bypass the cache.

Each slot is indexed by the compiler and validator file fingerprints and the
ordered DXC arguments, including logical name, entry, profile, debug and optimization
flags and normalized defines. The versioned record contains the full lookup key,
the entry fingerprint, transitive include manifest and the complete DXIL container
with a separate bytecode digest. Editing content replaces the slot instead of
accumulating a file for every edit. Dependencies use logical paths and content
fingerprints. The first level is per compiler. Identical concurrent
requests share a lock and the first successful compile.

Both levels recheck dependencies, including missing candidates that preceded
a successful include. A hit restores the current checkout's paths for manual reload.
A stale manifest, invalid size, bad checksum or missing file falls back to DXC.
Only successful compilations are stored. Writes replace a file atomically in the same
directory. The checksums detect accidental corruption. Keep this directory local
and trusted. There is no automatic eviction across compiler versions.

| Environment variable | Effect on the next compiler instance |
| --- | --- |
| `BOREAL_SHADER_CACHE_DIR` | Override the base directory, normally `%LOCALAPPDATA%/BorealEngine/cache/shaders`. Schema files live under `dxil-v1/`. |
| `BOREAL_SHADER_CACHE=off` | Bypass memory and disk for a control run. |
| `BOREAL_SHADER_CACHE=clear` | Remove only shader records of the current schema, then cache normally. Unset after the test to prevent clearing at every initialization. |

Debug and Release log a `ShaderCache` summary when the compiler shuts down.
`unique` counts distinct argument sets, `memory` and `disk` count hits, and
`compiled` counts DXC attempts. Times are accumulated CPU durations for lookup
(including dependency checks), compilation and storage. They exclude initial DLL
fingerprinting, entry loading, driver PSO creation and scene loading.

### Pipeline scheduling

Engine startup lends its JobManager to the render device. Geometry, translucency,
shadow and sky pipeline factories can run alongside owner-thread work. Deferred
lighting builds four independent output permutations before allocating constants.
Each scope joins before its results are consumed, including on failure. Keep
resource allocation, command recording and queue submission on the owner.
Tools that omit the job manager run the same factories inline.

Set `BOREAL_PIPELINE_JOBS=off` for a serial comparison. Compare the wall time
reported by `Deferred passes ready` across matching cold and warm runs.
ShaderCache and PSO counters sum individual requests that can overlap and
include time spent waiting for bucket locks. Do not add them to estimate startup.

Manual Hot Reload checks dependencies on request. Up to eight jobs build candidate
PSOs while the active pipelines continue rendering. The engine polls completion
between submissions. A repeated request supersedes the current batch and snapshots
known dependencies at click time, even while the old workers finish. Stages of a
single PSO must agree on each shared dependency's fingerprint. Compilation errors,
input changes or a failed idle wait on Direct, Compute or Copy keep the active set
and its revision unchanged. DXC errors include the source, entry point,
target profile, defines and compiler output even on first use in Release or
Deploy. A reload invalidated by a source change names the dependency.
The owner compares replacement dependencies with the request snapshot and
checks the files again after the GPU wait. Changed, removed or added shared
C++/HLSL headers require a restart. Each compile must observe one consistent
version of a given include before its DXIL can enter either cache.
Request another reload after correcting a source. Successful batches still wait
for GPU idle once before swapping native objects. The device drains outstanding
work before destroying its compiler and pipeline cache.

Release measurement on an RTX 3070 Ti Laptop GPU, Intel Sponza, native PSO
library disabled. Each cell is the median of three launches of the same harness.
Startup includes Engine creation, scene import and loading screen setup through
the point before drawing the first frame. Cold and warm refer to the Boreal
DXIL cache only.

| Scope | Serial | Pipeline jobs |
| --- | ---: | ---: |
| Deferred pass initialization, cold | 3670 ms | 1542 ms |
| Deferred pass initialization, warm | 760 ms | 494 ms |
| Startup, cold | 7386 ms | 5162 ms |
| Startup, warm | 4548 ms | 3729 ms |

Both paths created 133 PSOs and compiled 93 unique shaders cold, zero warm.
Use pass initialization to isolate the scheduling effect. Other startup costs
varied between runs, particularly on the warm path.

### Pipeline state caching

The in-process manager owns stable pipeline handles. Its logical key identifies
the shader request, resource layout and pipeline state, including independent
blending and indirect draw arguments. SDK compute requests include their actual
bytecode. Root signatures are shared per device by their serialized bytes. An
indirect command signature is still created against the selected root signature.

The optional [D3D12 pipeline library](../engine/source/render/source/interface/d3d12/d3d12pipelinecache.cpp)
uses a separate native key. It covers the compiled shaders, serialized root,
input elements, render targets, depth/stencil, blend and raster state, topology,
sampling and flags. Pointers and padding never enter the key. Hot Reload builds
replacement PSOs from the new DXIL before swapping native objects on the existing
handles. A library miss or rejection falls back to normal driver creation.

| Environment variable | Effect |
| --- | --- |
| `BOREAL_PSO_CACHE=off` or unset | Use normal D3D12 creation and retain in-process reuse. |
| `BOREAL_PSO_CACHE=on` | Load compatible records and save additions at orderly device shutdown. |
| `BOREAL_PSO_CACHE=refresh` | Start an empty library for this run. Switch to `on` for the next run. |
| `BOREAL_PSO_CACHE_DIR` | Override `%LOCALAPPDATA%/BorealEngine/cache/pso` independently of the DXIL cache. |

Library support is queried on the active device. Files are partitioned by
schema, adapter LUID, driver version and runtime timestamp. D3D12 performs
its own compatibility check. The local checksum detects accidental damage.
Only use a trusted directory. A failed write leaves the previous file intact.
One file holds at most 65,536 named records and 256 MiB. Concurrent applications
can replace each other's additions. Library data stays resident while in use.

Use the `PSO` shutdown log to compare library initialization, lookup (including key
generation), native creation, storage and serialization separately. The root timer
covers reuse and creation after serialization. Check the `ShaderCache` log for zero
DXC compilations in both runs. The library is on demand and does not precreate
unrequested passes. Neither control clears the driver's own caches.

**Initial evaluation.** On an RTX 3070 Ti Laptop GPU, a Release harness
initialized the Showcase engine and loading screen for Intel Sponza. After one
library population run, four launches per policy used the same executable and
warm DXIL (zero compiles). The driver cache was left intact. Median native PSO
time for 133 pipelines was 44.58 ms with normal creation and 36.88 ms with
library initialization and lookup. The file was 567,982 bytes. Both paths
shared 45 root signatures across 133 requests. These figures cover CPU startup
work. Overall startup varied by hundreds of milliseconds. Keep the library
opt-in pending broader first-use measurements and a comparison with loading-time
replay. No frame-rate benefit is implied.

### Shared shader code

The [shared headers](../engine/shaders/shared/) define data read by both C++ and HLSL.
Keep fields and bit packing in one declaration. Use the C++ branch for type aliases
and layout assertions. For constant buffers, map contiguous CPU arrays to HLSL
vectors with a 16-byte stride. Check offsets with DXC reflection when editing a layout.
Debug and Release capture the shared headers when the shader compiler starts.
Lazy pipelines use those same definitions. A modified shared header blocks the
whole reload before compilation and keeps pending shader edits available. Restore the file
and retry, or rebuild the C++ targets and restart to apply a contract change.
Run the [shared header check](../engine/tests/render/README.md#shared-shader-headers)
after changing these layouts.

| Shared layout | Consumers |
| --- | --- |
| `geometry`, `material`, `culling` | Mesh transforms, GBuffer, indirect draws, motion history, LOD and GPU culling |
| `lighting`, `point_light`, `shadows` | Direct lighting, point light sorting and culling, CSM and GI sun visibility |
| `diffuse`, `gi_lighting`, `pixel_gi` | Sky, SSGI, screen tracing, ray generation, hit lighting and resolve |
| `postprocess` | Histogram, exposure, TAA, FXAA and tone mapping |

Keep entry points in HLSL files and include reusable functions through HLSLI
headers. The pipeline descriptor determines the active bindings for each
variant. The [hit lighting entry point](../engine/shaders/lighting/indirect/hit_lighting.hlsl)
declares these bindings before selecting primary or bounce shading. Both
[wide traversal kernels](../engine/shaders/raytracing/traversal/) bind their
own stack UAV and select a local capacity before including the shared stack.
When changing these headers, exercise both closest-hit and any-hit queries.

## From the scene to the screen

1. `Engine::frame` obtains the swap-chain back buffer. Main prepares the
   view and scene, then sends a recording callback to the
   [Render Thread](../engine/source/engine/source/renderthread.hpp).
   The callback sees render-owned data only. Its executor joins before
   returning, so the next simulation can mutate actors while recording,
   but the renderer cannot recycle its frame storage during that window.
   Direct callers without an executor still record inline.

   Standalone games without overlays can prepare one simulation tick ahead.
   The default overlay mode keeps update and draw paired. Showcase uses
   `EOverlayTiming::kLatest` for an interactive HUD over the preceding scene
   image. A late overlay must tolerate the newer input and game state.
   Use `Engine::getRenderDevice()` on Main to join before device work.
   Do not use retained device references to submit work from GameUpdate
   during overlap. Scene activation, resize, interactive debug UI and editor
   picking remain synchronized. A game frame targets
   that buffer directly. A visible editor viewport calls `renderViewport`,
   which applies the viewport settings and calls the same `render` function
   with a texture target.
   [EditorRendering](../engine/source/render/source/passes/geometry/editorrendering.cpp)
   scopes selection, isolation and placement previews to that viewport call.
   Picking exports an ID target after the G-buffer and reads one pixel after submission.
   The world grid uses scene depth after lighting and before translucency.
   Deploy excludes the editor rendering implementation.
   [RenderView](../engine/source/render/source/renderview.cpp) copies the camera
   and supplies the previous view-projection matrix to the scene. A change in
   jitter mode resets motion history. The renderer samples TAA jitter after
   scene preparation so a history reset restarts the sample sequence. Only
   the frame copy receives the offset. After submission, the view retains
   the jittered matrix for the next frame.
2. [RenderScene](../engine/source/render/source/renderscene.cpp) prepares the
   mesh and environment caches. Transform-only changes update existing draws.
   Scene and layout changes rebuild the list. Terrain and foliage draws follow
   the cached opaque range and are removed after frame submission.
   [FrameContext](../engine/source/render/source/framecontext.hpp) borrows
   the prepared scene, view, settings and shared resources for one frame.
   RenderScene copies the directional light, point lights, shadow budget
   and sky controls into render-owned storage before declaring passes.
   Geometry and lighting read the same context. Their results stay separate
   and remain available through Render Graph recording.
   [Geometry](../engine/source/render/source/passes/geometry/geometry.cpp)
   selects LODs, prepares sorted indirect draws, and runs the depth prepass
   and G-buffer. When both passes run, optional Hi-Z culling filters the
   frustum result against a farthest-depth pyramid. If filtering fails,
   the frustum result remains available. Terrain and foliage use direct draws.
   [Deferred Decals](#mesh-decals) blends marked mesh layers into the base color before lighting.
3. [Lighting](../engine/source/render/source/passes/lighting/lighting.cpp)
   selects the active lighting paths, prepares shadows and visibility, then
   shades opaque pixels into an `RGBA16_FLOAT` HDR target. It resolves
   indirect diffuse lighting, draws the sky, and composites reflections.
   Some ray and screen-space traces start ahead of deferred lighting.
   The lighting result exposes HDR color, shadow bindings for translucent
   draws, and the textures selected for postprocessing and Render Graph.
   Per-frame ray data stays inside the lighting subsystem.
4. Forward translucency blends sorted draws into the HDR scene color.
   Postprocessing leaves the back buffer in `kPresent` or the viewport
   texture in `kShaderResource` for UI composition.
5. The renderer executes pending direct command lists and passes the returned
   fence value to the consumers that track frame submissions. The engine
   draws applicable overlays and UI before calling `present()`.

Follow the calls in [Engine::frame](../engine/source/engine/source/engine.cpp)
and [DeferredRenderer::render](../engine/source/render/source/deferredrenderer.cpp).
After scene preparation, `DeferredRenderer::recordFrame` builds a single
[FrameGraph](../engine/source/render/source/rendergraph/framegraph.hpp)
for the viewport or back buffer. Render Graph records diagnostics at the end of
the graph in development builds. Scene loading, UI and presentation stay outside it.

## Frame output and failure handling

[WindowResize](../engine/source/engine/source/renderrecovery.hpp) keeps the
latest nonzero client size. Resizing waits for all queues. If replacement
frame targets fail, the engine attempts to restore the previous back-buffer
size. A usable fallback receives one retry after 500 ms. Without compatible
buffers the engine keeps processing window events and retries at that interval
until drawing is safe. Editor viewport dimensions remain independent of the
window. After an allocation failure, the editor keeps the previous viewport
and waits 500 ms before retrying the same size. A new size can be attempted
immediately. Camera aspect changes follow successful game-target changes.

`ITexture::uploadPixels` reports completion for standalone uploads and recording
success for uploads into a caller-owned list. The latter still needs a successful
submission and fence. Failed default texture initialization discards the entire
set. Material, environment and UI code never publishes the failed texture.
The environment cache keeps successful textures and retries missing GPU
allocations or uploads on the next lookup after a delay. The delay starts at
one second and doubles up to 30 seconds. An unreadable source stays unavailable
for the lifetime of that cache.
An unsuccessful CPU wait prevents overwriting the corresponding light or ImGui
buffers, replacing an in-use font atlas or mapping an unfinished picking copy.

`IRenderDevice::acquireCommandList` returns a borrowed pointer to a recording
list or `nullptr`. `submitCommandList` takes the list by reference and returns
whether the queue accepted it. The caller must stop on either error. Successful
submission queues the list for `executeCommandLists`. It does not imply completion.

Render Graph acquires all lists in a parallel batch before scheduling recording
jobs. A failed reset, close or resource transition prologue stops the batch.
Failure to signal can occur after native execution has started. The device
blocks new work and retains the affected lists until shutdown. The renderer
skips the FXAA retry, history updates and readbacks on terminal failure.
Recoverable frame errors identify the failing stage and whether a second
attempt without FXAA succeeded. Consecutive identical reports are suppressed
until recovery, a change in resolution or a different failure. The renderer
still retries each frame and invalidates history on every failed frame.

When local GPU timings are enabled, each submitted list with timestamp
queries holds a reference to its diagnostics frame. Collecting the results,
losing the readback or destroying an outstanding list retires that reference
exactly once. A failed map contributes no sample. Other lists for the same
frame can still publish their timings.

After recording stops, standalone renderer and ray tracing owners call
`waitForDirectRelease` before destroying resources. Successful submissions
require at most a wait for the last Direct fence. If submission failed, the
last published fence can belong to an earlier frame. An invalid fence, a
failed wait or a terminal submission error triggers `waitForShutdown`.
Viewport picking keeps both the source texture and the readback buffer on
the copy command list so that a failed CPU wait cannot release either early.

Scene upload fence zero means no work. A pending fence delays activation.
The model cache publishes a model only after recording all required
material texture and geometry uploads. A recoverable allocation failure puts
its payload back in the active scene's upload queue with a one-second delay
for that model. An incomplete destination scene fails activation and leaves
the previous scene active. A new level request can try again.

An invalid upload fence, a stopped submission worker, device removal or a
failed Present stops the frame loop. The samples and Editor return failure.
Automatic device recreation is outside this recovery path.

The first observer of device removal logs the reason once per device and
blocks new allocations and submissions on Direct, Compute and Copy. This
also applies to fence queries, waits, same-queue joins, empty submissions
and shutdown before Present. Deferred releases use the invalid fence to
retain resources until teardown. On a live device an idle wait checks
all three queues. Only a change in the set
of failing queues or a successful wait resets duplicate suppression.

Shutdown waits for Direct, Compute and Copy. If the normal waits fail, the
owner drains the submission worker even after device removal. The worker joins
before the device destroys its queues, fences and command pools. On a live
device the fallback places a separate native marker on each queue in turn. It never advances an application fence to stand
in for lost submissions. The synchronous wait uses
[SetEventOnCompletion](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12fence-seteventoncompletion)
with a null event. Only if the fallback also fails during shutdown does the
backend call [RemoveDevice](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device5-removedevice)
on the unusable D3D12 device before releasing resources.

## Frame graph

[RenderGraph](../engine/source/render/source/rendergraph/rendergraph.hpp)
keeps surviving nodes in dependency order. A read consumes the latest write.
Declare both accesses for blending or a partial update. A write alone allows
the compiler to drop an earlier overwrite. Imported outputs and side effects
such as picking keep the work that produces them alive.

- `addPass` supplies a direct command list and applies declared entry states.
- `builder.allowParallelRecording()` opts a callback into recording on either
  the owner or a JobManager worker. Declare CPU dependencies with graph values.
  Captures and private resources must be immutable or exclusive to the callback.
  Use only the supplied list. Do not submit, wait or depend on thread-local state.
  After culling, build contiguous batches of up to four lists. Check each
  candidate against every earlier member for dependencies and overlapping
  physical bindings, including aliased transient slots. The first conflict,
  group, guard or side effect ends the batch. Each list has its own allocator
  and recording state. Workers log bindings locally while the owner records
  the first list. The owner joins, merges Render Graph diagnostics and submits
  lists in schedule order. Worker callers and devices without jobs record
  serially. For A/B runs set `BOREAL_PARALLEL_RECORDING` before launch to
  `off` (serial) or `2` (pairs). Neither changes graph declarations.
  CPU profiling zones include `Record graph owner` and `Record graph worker`.
- `builder.splitRaster(...)` records one logical raster pass in ordered
  command lists. Choose the list count after the culling output is available.
  Every callback binds its own attachments, viewport, pipelines and descriptors.
  Only slice zero clears and owns the compiled state chain. Other lists use
  local resource state tracking. The renderer submits slices in draw order and
  combines their observations into one node. The callback must keep identical
  attachment states and avoid UAVs, exit transitions and shared CPU writes.
  Per-node `recording_ms` includes scheduling, joins and submission for these
  passes. `command_lists` counts the actual recorded slices.
- Depth prepass and G-buffer keep indirect groups intact. Packed depth commands
  form a prefix on list zero. G-buffer partitions advance a cut inside an
  indirect group to its end. Direct draws following GPU batches and terrain
  stay at the end. Use `BOREAL_GEOMETRY_RECORDING=off`, `2` or `4` to compare
  list counts independently of shadows. The global recording limit still applies.
  The default requests two lists at 256 estimated CPU draw submissions and
  one below that threshold. Four-way splitting is opt-in. See the
  [geometry measurements](../agent/tasks/088-render-thread.md#geometry-recording).
- Point shadows partition the ordered light list into up to four independent
  ranges with at least eight cubes per range when split. Each cube stays on
  one command list. All ranges use the same GPU timing path so their durations
  accumulate in one frame sample. Compare CPU latency using the recording
  statistic in Render Graph, which includes scheduling, joins and submission.
- `addGroup` schedules CPU work. It cannot append passes while recording,
  request entry or exit transitions or write unbound transient slots.
- `createValue` carries CPU results such as a draw list or a selected output.
- `FrameRecording` is passed explicitly to the graph and picking pass. Before any frame
  attachment allocation or command recording, `executeFrame` walks the root
  declarations backwards from imported writes, explicit outputs and side
  effects. Reads preserve the preceding writer. Only an unconditional complete overwrite kills
  the previous version. A skipped conditional write preserves its prior producer. Ordering constraints alone do not keep producers alive.
- Only surviving passes contribute lifetimes and physical slots. Only live
  groups run their CPU callbacks. Declare dependencies between groups on the
  parent graph, including values selected dynamically by a producer. Observed
  bindings enrich Render Graph diagnostics and do not affect liveness.
- GPU mesh culling, both depth pyramids, indirect draw arguments, shadows,
  the tile mask and light sort, deferred MRTs, screen reflections, temporal AA,
  metering, picking and preview are declared on the frame before compilation.
  Each frame has one build ID, one schedule and one pair of physical slot tables.
- GI, AO and their fallback paths are declared before compilation. A runtime
  guard can skip recording a pass when its inputs are unavailable or a preferred
  path succeeded. Guards do not edit the schedule or change allocation. For
  example, XeGTAO plans spatial scratch even if NRD ultimately succeeds. The
  resolve consumes the NRD result or the predeclared spatial fallback.
  Deferred lighting reads the AO texture directly and resolves the CPU
  visibility pointer while recording its own commands. A traced sky skips AO
  unless a preview needs the mask. Skipped AO invalidates its history without
  recording a separate command list.
- RenderGraphContext tracks attachments, SRV/UAV tables, readback and indirect
  arguments at bind time, including multi-dispatch passes. Declare explicit
  exit states with `builder.finish`. Native extensions report their boundary
  bindings and retain responsibility for their internal scratch resources.
  D3D12 reconciles entry states in final submission order. CPU readback of
  editor picking IDs runs after the frame fence has been recorded.

Depth, G-buffer attachments and HDR are logical frame textures. The graph
binds their borrowed pointers in `FrameResources` after successful allocation.
AO, reflection targets, depth pyramids, exposure
histograms, mesh culling outputs and light tile masks are allocated as needed.
TAA and exposure import their previous and next histories. The **Execution**
tab of the Render Graph window shows the surviving node order and culled
pass and group count, declared accesses, producers, use
intervals and physical IDs, including branches selected while recording.
The tab separates compile-time culling from skipped guards. CPU durations cover
declaration, compilation, physical binding and recording (including diagnostics).
Transient savings compare the sum of live logical DEFAULT resource sizes to
unique physical slots. They exclude imports, CPU-visible buffers, unused pool
capacity and heap fragmentation. The resource table shows live allocation sizes until Freeze Frame captures them. Repeated IDs should only be counted once.

### Barrier plan and validation

Compilation tracks each physical slot in execution order.
The first use requests a state from the backend. A matching next use can reuse
a confirmed state, even when a new logical handle takes over a slot. Unspecified
accesses and runtime guards break this chain. The backend batches the remaining
transitions and resolves queue entry states. A pass marked `singleDispatch()`
can defer UAV ordering to a subsequent unconditional use. A transition away
from UAV supplies that ordering, while consecutive UAV uses require a barrier.
Multi-dispatch passes keep their internal UAV synchronization.

A context resolves only handles declared by the current pass. When frame
diagnostics are enabled, observed bindings of graph resources are checked
against the pass declaration and the physical lifetime before the inspector
adds extra edges. Access issues identify the pass, resource and reason. Native
SDK internals and immutable materials remain outside this check.

Shadows use the frame graph directly. The draw-command cache feeds receiver classification,
caster culling, directional atlas rendering, shadow resolve and point-light
cube maps. The graph allocates the receiver mask, indirect arguments, atlas,
visibility and cube maps. Atlas and visibility previews survive lighting.
The pass retains the draw cache and fence-protected CPU uploads.

GI derives the trace layout from frame dimensions, lights and quality settings.
SSGI separates tracing, filtering and composition. Diffuse sky separates
primary generation, intersection, misses and denoising. Pixel tracing schedules
primary batches, individual bounces, visibility, shading, filtering, resolve
and optional composition. Paired primary and shadow batches share logical
buffer handles up to the last declared consumer. Compatible scratch slots
can then be reused. Temporal history, acceleration structures, lighting caches
and denoiser internals retain their cross-frame owners.

### Multi-queue execution

Passes default to Direct. Use `builder.setQueue(ECommandListType::kCompute)`
or `builder.setQueue(ECommandListType::kCopy)` in setup to opt in. CPU groups
and split raster passes require Direct. Declare every shared resource and any
ordering token, including native or dynamically selected inputs. A callback
may only issue commands valid for its queue. A GPU wait cannot synchronize
host reads. Map readbacks after completion of the final Direct fence.

After culling, the compiler reconstructs read-after-write, write-after-read
and write-after-write hazards for live textures, buffers and graph values.
`queueSteps()` exposes one entry per scheduled pass. A wait token is the
producer's schedule position plus one, zero means no dependency. Per-queue
clocks carry transitive dependencies. A physical slot is eligible for reuse
only if every queue's last use of its old contents precedes the new first
use. A later schedule index alone cannot establish this across queues.

A queue switch, a producer signal or an incoming wait splits a batch.
Parallel CPU recording stays inside a batch. State reuse stops at the split.
Guarded batches forward waits even when all callbacks skip. Secondary queues
join Direct before the caller submits the final tail and records its fence.
The graph owns submission during execution. Submit external producers first.
The render device can add further waits for tracked resources, including shared readers.

Direct-only graphs keep the existing deferred submission and ordered reuse
of GPU-only slots. In a mixed graph, the previous Direct join also orders
GPU-only slots used exclusively on Direct. Any Compute or Copy use across
the aliases of a slot requires completion before borrowing it from an older
frame. Within a graph both paths can reuse slots proven safe by the plan.

### GPU Submission Thread

Set `BOREAL_GPU_SUBMISSION_THREAD=1` to move native D3D12 submissions to
a dedicated CPU worker. Leave it unset for inline execution. This switch
is independent of parallel recording and Async Compute. GI retains its
Direct queue default. See [frame threading](../agent/tasks/088-render-thread.md#gpu-submission-thread)
for ordering and lifetime rules.

### Async point light experiment

Set `BOREAL_ASYNC_POINT_LIGHTS=1` to schedule tiled point light culling
and its optional GPU sort on Compute before the first PointShadow draw.
This requires tiled lighting, at least 16 active lights and a point shadow
target. The tile masks depend on the camera and light data. Deferred lighting
resolves shadow slots once the cube maps are available. GI stays on Direct
by default.

### Async depth hierarchy experiment

Set `BOREAL_ASYNC_DEPTH_PYRAMID=1` before launch to try the screen-space
hierarchy on Compute. Select FidelityFX SSSR tracing for SSR or SSGI and
enable directional shadows. Linear tracing alone has no hierarchy to move.
The occlusion pyramid stays on Direct because the next culling pass needs it.

`overlapWithWriter(atlas)` lets an independent Compute callback run before
the atlas writer. Compilation respects live resource hazards, CPU groups
and side effects. The writer closes its own batch so that Shadow resolve's
depth acquisition cannot stall the shadow draw. The opt-in requires CPU
captures safe for early execution and complete graph declarations.

Two Release PIX Timing Captures per mode on Intel Sponza at 1280 x 720
covered 145 complete frames per mode. The hierarchy overlapped the sun draw
in 144 Async frames. Median time from G-buffer end to SSR end increased from
1.589 to 1.646 ms. Full GPU span (mesh culling through FXAA) changed in
opposite directions across the two pairs. Keep Direct as the default.

### Async primary GI experiment

Set `BOREAL_ASYNC_GI=1` to schedule diffuse primary ray generation and
closest-hit traversal on Compute alongside the directional shadow atlas.
Use the shared compressed scene, separate diffuse and specular rays and
a diffuse path without a screen hierarchy. The primary passes consume
scene preparation, depth and normals directly. The lighting receivers CPU
group explicitly allows independent work to cross it. Guard predicates
must be safe to evaluate at the new position. Sky resolve, shadow lookups,
shading and secondary rays stay on Direct.

Release x64, Intel Sponza at 1280 x 720, FidelityFX SSSR reflections,
`BOREAL_ASYNC_DEPTH_PYRAMID=0`, four PIX Timing Captures after 60 warmup
frames, Async / Direct / Direct / Async. Median GPU span from mesh culling
through FXAA was 28.097 vs 27.848 ms in the first pair and 26.801 vs
26.793 ms in the second (Async vs Direct). The two primary events together
overlapped 93.8% of the directional shadow interval at the median. Across
140 Direct and 142 Async frames, the G-buffer end to Sky misses end span
was 7.709 vs 7.742 ms. PIX intervals include scheduling stalls and may
overlap. Keep Direct by default.

### Frame graph validation

Release D3D12 offscreen validation on an RTX 3070 Ti Laptop GPU covered
32 checks per scene, including resize, pass toggles, debug outputs, history
changes and fallback paths. Repeated the Sponza to Cornell Box to Sponza
transition on a single renderer. No graph access issues or D3D12 validation
messages were reported. All tracked allocations were released at teardown.
The largest change in mean green channel versus the previous graph was
0.039 on a 0–255 scale. This check can miss localized visual changes.

| Scene | Median compile (ms) | Logical / physical at 1080p | Reused capacity (MiB) |
| --- | ---: | ---: | ---: |
| Intel Sponza | 0.0207 | 56 / 49 | 168.44 |
| Cornell Box spheres | 0.0155 | 41 / 37 | 110.88 |
| Many lights | 0.0243 | 142 / 137 | 110.94 |
| PBR materials | 0.0175 | 52 / 46 | 160.50 |

Medians include all 32 sampled configurations at 960 and 1920 pixels wide.
Capacity uses the initial 1920×1080 FXAA configuration. Keep compiling each
frame until measured costs justify caching layouts across changes to imports,
histories and pass options. The resource manager smoke test also exercises
dead producers, guard skips, UAV ordering, invalid bindings and RGB readback
when three logical textures reuse two physical allocations.

For preview regression checks, use Intel Sponza and Many Lights. Select
point shadow depth, specular IBL, specular response, temporal color,
automatic exposure, tone-mapped color, raw SSGI and SSGI source. Enable the
corresponding producer for each check. Use TAA for temporal color and FXAA
for the intermediate tone-mapped color. Inspect the Execution tab for
access issues, including on the first frame after switching. A preview
without an available producer leaves the output unchanged.

## Pass lifecycle

[DeferredPasses](../engine/source/render/source/deferredpasses.cpp) groups the
passes used by the deferred renderer. Add each new top-level pass to
`DeferredPasses::forEach` once. Top-level passes forward notifications to
their active children, including the current AO implementation.

Implement only the hooks a pass needs. The compiler checks for each call
when instantiating the visitor.

- `resize(width, height, targets)` stages textures in the same
  [resize transaction](gpu-resources.md#resize-and-shutdown) as the shared
  [frame resources](../engine/source/render/source/frameresources.hpp).
  Only the renderer commits the transaction.
- `invalidateHistory()` resets motion-dependent data. Postprocessing resets
  TAA separately so exposure survives a motion reset.
- `recordSubmission(fence)` receives the direct queue fence even for passes
  skipped this frame. Track actual buffer use before advancing a ring slot.
  Lighting forwards this notification to indirect diffuse even when
  the main lighting draw is skipped.

The renderer schedules draws explicitly. Visiting a pass never runs its
draw or dispatch commands.

## Depth pyramids

[DepthPyramids](../engine/source/render/source/passes/depthpyramids.cpp) keeps
pipeline state and declares two optional R32_FLOAT mip chains. The transient
pool owns their physical textures. Occlusion culling reduces prepass depth
with max before the G-buffer. Hierarchical SSR and SSGI share one min
reduction after the G-buffer. Linear traces skip that reduction when neither
effect needs it.

## G-buffer contract

The depth target uses `D32_FLOAT` with near depth 0 and far depth 1.
Without a depth prepass, the G-buffer pass clears and writes depth itself.
It clears all seven color targets even when G-buffer drawing is disabled.

| Target | Format | Shader output |
|---|---|---|
| 0 · Base color | `RGBA8_UNORM_SRGB` | RGB combines the texture, vertex color and material factor. Alpha is 1 for covered pixels and 0 after clear. |
| 1 · Shading normal | `RGBA16_FLOAT` | XYZ stores the signed world-space normal. W stores roughness filtered for specular anti-aliasing. |
| 2 · Material | `RG8_UNORM` | R is perceptual roughness. G is metallic. glTF texture channels G and B scale the respective material factors. |
| 3 · Motion | `RG16_FLOAT` | Previous UV minus current UV. Add this vector to the current UV to look up history. |
| 4 · Geometry | `RGBA16_FLOAT` | XY stores the octahedral face normal. Z stores a smooth-surface offset. W marks hits that need directional shading. |
| 5 · Emissive | `RGBA16_FLOAT` | RGB stores emission. Alpha stores material occlusion for lit surfaces and −1 for unlit surfaces. |
| 6 · Specular | `RGBA8_UNORM` | RGB stores the specular-glossiness workflow's reflectance at normal incidence. Alpha selects that workflow when positive. |

Check the [format constants](../engine/source/render/source/deferredrenderformats.hpp)
against the [shared MRT layout and encoder](../engine/shaders/geometry/gbuffer.hlsli)
when changing a channel. The [mesh](../engine/shaders/geometry/gbuffer.hlsl)
and [terrain](../engine/shaders/terrain/gbuffer_terrain.hlsl) entry points use the
[same vertex transform](../engine/shaders/geometry/gbuffer_common.hlsli).
Mesh shading computes derivatives before the alpha test. Terrain supplies
a zero surface offset. Each lighting pass reads only the targets it needs
and uses the [material helpers](../engine/shaders/lighting/surface_material.hlsli)
to distinguish explicit reflectance from the metallic workflow.

The [space transforms](../engine/shaders/common/space_transform.hlsli) reconstruct
world position from pixel center, depth and the inverse view-projection matrix.

## Mesh decals

A single mesh binding in a .bscene or .bmodel can opt into the
`"render_role": "mesh_decal"` path. Omitting the field keeps the standard
surface path. Intel Sponza uses it on three floor overlays. Other BLEND
meshes retain their original rendering behavior.

[Deferred Decals](../engine/source/render/source/passes/geometry/meshdecalpass.cpp)
runs on Direct after the G-buffer. It reconstructs each lit receiver's world
position and checks the geometric normal against shallow LOD0 triangle
prisms. The [spatial index](../engine/source/render/source/passes/geometry/meshdecalgrid.cpp)
uses 25 cm cells and a 5 cm projection depth. The initial triangle bounds
include the barycentric tolerance scaled by the span of each axis, so a
valid projection near a long edge can reach an adjacent cell. The builder
projects each candidate cell onto the depth and barycentric axes. It discards a reference
only when the entire cell falls outside a projection plane. The third edge
uses the combined barycentric gradient with an allowance for FP32 rounding.

Cells with at least nine local candidates normally split into 4 × 4 × 4
subcells of 6.25 cm. The [shared layout](../engine/shaders/shared/mesh_decals.hlsli)
marks a split cell with `kDecalSubgrid`. Its first reference points to
65 absolute offsets in the same buffer. Two adjacent offsets delimit a
sorted list, including empty lists. Sparse cells keep their direct ranges.
If fine coordinates or offsets would overflow, the builder keeps the flat
range. Rebuild both the executable and cooked shaders when changing this layout.

Oversized prisms stay in the global list. Each mesh binding contributes at most once per
point, with the closest projection winning. Use separate
bindings for intentional overlapping layers. Bindings composite in scene order.

The [shader](../engine/shaders/geometry/mesh_decals.hlsl) blends linear
base color into the sRGB attachment. It preserves coverage alpha, depth,
motion and all other material outputs. SSR and screen GI already consume
the resolved color. The overlay itself casts no shadows.

[Ray Hit Lighting](../engine/shaders/raytracing/ray_material.hlsli) uses the
same [world-space query](../engine/shaders/geometry/mesh_decal_query.hlsli)
for indirect diffuse and specular hits on both Radeon Rays and DXR, including
surfaces outside the camera view. It uses the unbiased hit and geometric normal. The incoming ray cone,
decal UV gradients and texture dimensions determine the mip. Composite the
linear layer over the textured or constant base color before deriving F0
and diffuse reflectance. Full BRDF continuation sampling uses that material
too. Shared incident lighting remains independent of the local decal.
Sky misses and shadow queries bypass material evaluation.

The graph uploads a changed grid once. Raster, primary shading and bounce
passes read the same three buffers and texture table in register space 4.
A grid revision change rejects stale ray lighting history. Scenes without
decals select shaders without these bindings or lookups.

## Lighting and visibility

The PBR path evaluates a Cook–Torrance BRDF with GGX, Smith masking and
Schlick Fresnel. For metallic-roughness materials, reflectance at normal
incidence interpolates from 0.04 to the base color as metallic increases.
Specular anti-aliasing uses the larger of material roughness and filtered
roughness. Directional shadows use cascades. Point lights can use cube
shadow maps and per-tile light masks. The **Lighting model** menu also offers
Diffuse and Blinn-Phong.

For diffuse image-based lighting (IBL), the renderer can trace sky visibility
through the selected backend. A traced sky texture already includes visibility. The environment irradiance
fallback can use raster SSAO, compute SSAO or XeGTAO. This explains why an
enabled AO pass can have no consumer in the final view.

See the [BRDF](../engine/shaders/lighting/brdf.hlsli),
[deferred lighting shader](../engine/shaders/lighting/direct/deferred_lighting.hlsl) and
[lighting pass](../engine/source/render/source/passes/lighting/direct/deferredlightingpass.cpp).

### Ray tracing backend selection

Set the process environment variable `BOREAL_RAY_TRACING` before launching Editor or Showcase.
Lighting reads it once during renderer creation. Quality presets, scene changes and shader reloads
keep that request. An unset or empty variable selects Auto.

| Value | Behavior in this build |
|---|---|
| Unset, empty or `auto` | Try DXR on the first frame that needs tracing. Log the reason once and use Radeon Rays if DXR cannot initialize. |
| `software` | Initialize Radeon Rays directly on the first frame that needs tracing. |
| `dxr` | Require DXR during renderer creation, even when tracing is initially disabled. Fail startup if unavailable. |

The values are lowercase. Invalid values stop renderer initialization. The DXR device probe checks
Tier 1.1 or later, the engine's Shader Model 6.6 profile and the Direct command-list build interface.
The probe submits no build or trace commands. On an eligible device, `auto` and `dxr` require
both [inline queries](../engine/shaders/raytracing/traversal/dxr_trace.hlsl) and the shared
[surface update pipeline](../engine/source/render/source/interface/d3d12/d3d12raypipelines.hpp).
The startup log distinguishes a failed capabilities query, missing DXR support, an insufficient
tier and the first pipeline that failed to initialize (visibility, closest hit or surface update).
If `auto` falls back, hover over the active backend in the Ray Tracing window to see the reason.
The [CPU checks](../engine/tests/render/README.md#ray-tracing-backend-selection) cover these paths.
Later scene failures leave the backend
unchanged and suppress tracing of the invalid scene. The [renderer checks](../engine/tests/render/README.md#dxr-renderer-checks)
exercise strict selection, lighting switches and scene replacement.

[Scene preparation](../engine/source/render/source/raytracing/raytracingscene.cpp) builds a native
TLAS even for a single mesh. Its instances refer to persistent local BLAS regions in one buffer.
Matching draws share a region when the mesh, LOD and filtered indices agree. A transform update
keeps the original BLAS addresses, updates the TLAS in place and refreshes the world-space data
of moved draws. It advances the geometry revision while preserving denoiser history. A new mesh
snapshot, changed LOD, winding reversal or potentially different triangle set triggers a rebuild.
The native filter transforms local triangle area vectors with the linear transform's cofactor matrix.
Translation cannot change the filtered primitive order. Bounds on both accepted and rejected areas
allow conservative refits without scanning mesh triangles. A sky-only scene can acquire material
tables in the same frame as a TLAS update. If a replacement snapshot fails to build, the previous
hierarchy retires behind its Direct fence so the next attempt can reclaim that memory. See the
[standalone checks](../engine/tests/render/README.md#dxr-inline-query-check).

The [selector](../engine/source/render/source/interface/raytracingselection.hpp) keeps software
initialization failures separate from the DXR diagnostic. If software creation also fails, the
renderer retains the existing fallback paths for lighting. The optional async GI experiment only
applies to the software backend.

## Indirect diffuse and reflections

Open **Render → Passes → Indirect Diffuse** to choose a GI method. Its
**Rays** tab reports per-stage counters for the selected tracing backend.

| Method | Where the indirect signal comes from |
|---|---|
| SSGI | Screen-space rays sample lighting from visible surfaces. |
| Software GI | The selected backend traces scene geometry from screen pixels. Light inputs include the sun and the first active point light. |
| SSGI + Software GI | Pixel GI sends unresolved screen rays to the selected scene backend for a single diffuse bounce with sky bounce enabled. |

The shared ray tracing scene uses opaque mesh instances with source
geometry. Alpha-masked meshes and the terrain and foliage draws appended
later to the frame list fall outside this set. Pixel GI can share primary
hits with the Diffuse Sky pass. Its filter choices include temporal
bilateral filtering, NRD REBLUR and NRD RELAX.

The screen source lacks ray-dependent GGX highlights. Both hybrid screen
tracing and hit reprojection keep the BVH path for metallic surfaces, explicit
specular materials and roughness below 0.5. Rough dielectrics can still use
the diffuse screen approximation. Unlit hits return base color in software
reflections and terminate diffuse paths. The hit cache skips entries where
a nearby hit could require a point shadow test that the producer skipped.

The [GI signal range](../engine/shaders/lighting/denoising/radiance_range.hlsli)
reserves four stops for bright samples in FP16 history and NRD inputs.
Filtering uses linear radiance divided by 16. Resolve restores scene units
before writing the material-weighted result. Sky RELAX uses the same scale.
Raw sky and ambient occlusion stay in their original units.

BorealShowcase enables both screen-space reflections (SSR) and software
specular tracing with SSR fallback. In hybrid mode an early SSR hit with
at least 95% confidence can skip a software ray. The composite adjusts the
specular IBL already in the HDR image to account for the available reflection
signal. In **Render → Render Targets → Views → Reflection Sources**, red shows the SSR
weight, green the software contribution weight and blue the remaining IBL
weight before any visibility adjustment. **SSR hits** and **Indirect Specular Contribution** isolate the inputs.

When bilateral reconstruction misses a thin receiver, unoccluded environment specular can
leave a bright line across a shaded window grille. For such pixels the composite estimates
visibility from the four closest valid reflections and limits the correction using the light
on those neighbors. It scales only the fallback IBL. An isolated pixel keeps its original
IBL. See the [matched silhouettes and material measurements](../agent/research/software-tracing-budget/presets.md#missing-reflection-samples).

See [sample settings](../samples/borealshowcase/config/settings.json),
[GI selection](../engine/source/engine/source/debugmenu.cpp),
[software tracing](../engine/source/render/source/passes/lighting/diffuse/raytracedgi.cpp),
[SSGI composition](../engine/shaders/lighting/diffuse/ssgi_composite.hlsl) and
[reflection composition](../engine/shaders/lighting/specular/ssr_composite.hlsl).

## Render quality

[RenderPassSettings](../engine/include/engine/render/rendersettings.h) groups lighting controls
under `direct`, `shadows`, `ambient_occlusion`, `indirect_diffuse`, `indirect_specular`
and `ray_tracing`. The last group holds shared BVH, scheduling and lighting cache
options. `geometry` controls culling, sorting, depth, G-buffer, sky drawing and
translucency. `postprocess` controls TAA, exposure, tone mapping and FXAA.
`isTaaActive` checks the output view and G-buffer availability for both camera
jitter and temporal resolve.

Configuration files keep their existing flat keys. For example,
`software_gi_pixel_resolution` maps to `passes.indirect_diffuse.resolution`.

Use **Render > Render quality** for a global preset. **Simple** in a pass
window changes its local budget. Depth Prepass and G-buffer share a mesh LOD
budget. Postprocess and FXAA share an edge search budget. **Advanced** exposes individual controls.
Switching views preserves values. **Custom** means the controlled fields
no longer match a [preset](../engine/source/engine/source/renderquality.hpp).

The debug menu stores explicitly selected presets in the project's ImGui layout
under %LOCALAPPDATA%/BorealEngine/DebugMenu. A global selection sets all budgets.
A local selection replaces only its budget. Editing a controlled value removes
the saved preset. Explicit overrides in the layout take precedence on restart.
With no saved selections or overrides the project configuration applies.

**Reset to Defaults** restores the pass controls and clears its saved preset.
Exposure resets to the current scene's EV. Authored light settings stay intact.
Use **Reset shared tracing** separately for the BVH, scheduling and caches
shared by diffuse and specular tracing.

| Budget | Low | Medium | High |
|---|---|---|---|
| Camera mesh LOD error | 4 px | 2 px | 1 px |
| Global directional shadow filter limit | Up to PCF | Up to PCF | Scene filter |
| Traced diffuse and specular grids at 1080p | Quarter, 480 × 270 | Half, 960 × 540 | Full, 1920 × 1080 |
| SSGI, rays per pixel | 4 | 8 | 16 |
| Linear SSR, steps | 32 | 64 | 128 |
| XeGTAO | Low | Medium | High |
| Raster or compute SSAO, samples | 8 | 16 | 32 |
| Point shadow filter | Unfiltered | PCF | PCSS |
| FXAA search steps per side | 4 | 6 | 8 |

Pixel GI presets use one ray per receiver and two interactions with Full BRDF, so
a sunlit floor can illuminate a wall and the wall can illuminate shaded tiles.
With active screen-space reuse all presets keep one interaction and preserve the
inactive BRDF and compaction controls. The trace grid scales in both dimensions.
Adaptive modes remain available in Advanced.

Global Low and Medium limit the sun filter to PCF. This preserves a scene's Hard
selection and avoids forcing unfiltered edges in scenes with softer shadows.
The local **Directional Shadows** selector shows Medium for this limit. Choosing
Low on that pass alone still forces Hard and makes the global selection Custom.
See the [calibration and limitations](../agent/research/software-tracing-budget/presets.md).

With two or more bounces, **Full BRDF Bounces** samples both cosine and GGX
directions and merges the sky into the path. The shared hit lighting cache
stores visibility and incident light for a cosine direction before applying
the hit material. Nearby hits on the same triangle reconstruct the direction
and apply their own BRDF and sampling weight. GGX continuations stay private,
even when a reflection reuses shadow visibility. If a private path already
includes the BRDF weight and no direct light is visible, primary shading
reuses its radiance without a second material lookup. Unlit reflections
still fetch base color. The BRDF and the GGX direction PDF use the same
distribution and view masking terms.

Only diffuse receivers allocate `BrdfCosineSamples`. With one sample per pixel
and screen hits disabled, generation searches up to four slots. An owner
stores the one-based probe and the cosine sample in one 32-bit record.
A matching follower stores the owner index instead. A full table leaves the
path private. Primary shading reads the selected path after the dispatch
boundary. It never follows an incomplete record in the generating dispatch.
Only owners can publish shared paths to reflections. Multiple samples and
screen hits keep individual paths. Lambert uses its own shader without
sample records, and reflections only read published hit lighting.

The sky bounce cache can share the terminal sky visibility of cosine rays
within a batch and sample index. A key mismatch falls back to an independent trace.

With Full BRDF, Sky Bounce Cache uses a 4 MiB owner table. The other sky
paths allocate the 20 MiB key and 16 MiB lighting tables when needed.
Hit Lighting Cache uses 4 MiB for owners and publishes 32 MiB of entries
only when reflections can consume the diffuse signal. With a single primary
sample, Full BRDF can share diffuse paths locally even without reflections.
A missing optional cache shader disables only the affected reuse path.
Cold tables retire independently after 30 submitted frames without use.
The resource manager releases each buffer after its last Direct fence.
These sizes exclude transient per-ray scratch, denoiser history and heap slack.
See the [tracing cache check](../engine/tests/render/README.md#tracing-cache-check).

The Advanced controls still allow manual bounce selection. Presets
target the configured methods, including disabled passes. They preserve
enable flags, denoisers, BVH, scene lights, exposure and the selected AA method.
The sun filter limit only reduces filtering for the current render. FXAA steps
have no effect while TAA is active. Mesh LOD error applies to meshes with
generated LODs in both CPU and GPU camera draws.
FidelityFX SSSR controls its own traversal. Compare GPU costs on the Profile tab.

### Tracing scratch and history

[Diffuse Sky and Software GI](../engine/source/render/source/passes/lighting/diffuse/indirectdiffuse.cpp)
share a window of complete samples. Each window fits at most 1920 × 1080 diffuse
rays, or one sample per pixel at Full and four at 960 × 540. The last window
may contain fewer samples. Sky adds unscaled misses to the running sum and
applies intensity and normalization once. GI consumes hits before the next
window overwrites them. When paired, the first window also traces reflections.
Their results occupy a separate range that stays valid until specular shading.

At 1920 × 1080, the 32-byte ray and 16-byte hit together use 94.92 MiB for
the diffuse window at 1–16 spp. This excludes specular rays, scratch space,
allocator padding and frame overlap. Hybrid SSGI retains an 8-byte screen hit
per sample until deferred lighting publishes the screen source. The last GI
window resolves all pending screen colors. Earlier windows already accounted
for hit distances. With three or more surface hits the generator alternates
between two ray arrays, while all secondary closest-hit queries reuse one
hit array. The terminal environment test uses the shadow any-hit flags.
The sky cache uses the local layer to separate owners. Cosine directions
depend on the world cell and the global sample index across windows.

Shared wide BVH traversal dispatches up to 2,048 groups of 128 lanes. Each
lane reuses its spill column for later rays at a stride of 262,144. The first
eight stack entries live in group memory. The remaining 56 entries require
224 bytes per concurrent lane, up to 56 MiB per shared dispatch. Compaction
caps only the dispatch dimensions and preserves the full active index list.
The Radeon Rays SDK can request a larger size from the same scratch buffer.
After 30 submitted frames with the same peak request at half capacity or below,
the buffer shrinks to that peak or retires on idle. Replacements wait for the
Direct fence covering the old buffer.

For traced diffuse and specular, NRD manages its temporal history. The engine
keeps one RGBA16F surface per active signal for resolve. Temporal bilateral
filtering, including same-frame fallback if NRD fails, adds a second surface
and two light textures. These extras retire after 30 submitted frames without
bilateral filtering. Disabling a signal for 30 submitted frames releases its
local history. Sample count changes invalidate the history while retaining
textures of matching dimensions.

NRD reads a separate linear view-depth guide for each signal. Sky, diffuse and
specular use R16F when the positive camera far plane is at most 32,752 units.
This keeps the background marker at twice the far distance within finite FP16
range. Longer views use R32F. A format change also renews the NRD history at
the same resolution. This does not change G-buffer depth, ray hit distances,
motion vectors or the format of the radiance textures.

XeGTAO keeps R32F depth. Its RELAX pass allocates textures only when it runs.
A successful sky trace suppresses this fallback outside AO previews. After 30
submitted frames without AO filtering, the denoiser retires its textures.
An AO preview or a return to irradiance lighting can recreate them on demand.

For [per-dispatch timings](../engine/tests/render/README.md#nrd-stage-timings-and-view-depth)
set `BOREAL_PROFILE_NRD=1` before launching a profiling build. Leave it unset
for normal GPU measurements.

## Postprocessing and inspection

Under [PostprocessSettings](../engine/include/engine/render/rendersettings.h),
`anti_aliasing` controls TAA and FXAA, `exposure` controls EV and metering,
and `tone_mapping.enabled` gates tone mapping, FXAA and automatic metering.
Use `setTaaImplementation()` to switch raster and compute pipelines at runtime.

**Render → Anti-aliasing** offers Off, FXAA and TAA. The
[AntiAliasing subsystem](../engine/source/render/source/passes/postprocess/antialiasing.cpp)
owns both passes and resets temporal history and jitter when TAA is bypassed.
TAA uses depth and motion to resolve HDR history before exposure. It requires
the final view, G-buffer and postprocessing with FXAA off. If the renderer
cannot allocate the TAA history textures, it keeps the camera unjittered and
uses FXAA for that frame when tone mapping is enabled. The requested mode
stays on TAA. The next frame retries allocation and starts with empty history
on success. If the graph cannot allocate the FXAA intermediate either, it
retries without FXAA before recording commands.

The [Exposure subsystem](../engine/source/render/source/passes/postprocess/exposure.cpp)
uses manual EV by default. With automatic metering enabled, manual EV acts as
compensation. Debug views pause metering and lighting views use manual EV.
Resizing preserves adaptation. Disabling metering resets its history. The
[histogram metering](../engine/shaders/postprocess/exposure/exposure_resolve.hlsl) computes a
target EV and adapts toward it over time using separate brightening and
darkening rates. The first valid reading initializes the history. See the
[exposure checks](../agent/tasks/032-auto-exposure.md) for reset and resize
behavior. The output shader maps exposed color with `x / (1 + x)` and
encodes sRGB. FXAA runs after tone mapping.
The **HDR Lighting (Clipped)** view clamps the HDR signal for display.

### Debug render targets

Open **Render → Render Targets → Views** in Showcase or **View → Render Target** in the
editor. **Final** restores the normal pipeline. The same camera and manual
exposure make the lighting comparisons easier to interpret.

| Group | What to inspect |
| --- | --- |
| G-Buffer | Logarithmic depth, base color, world and geometric normals, original and filtered roughness, metallic, stored specular RGB, emissive, material occlusion and motion vectors. |
| Occlusion and Shadows | Screen-space AO, the directional shadow map and CSM visibility. Material occlusion comes from the G-buffer and is separate from screen-space AO. |
| Direct Lighting | **Direct Only** isolates local and directional lights. **Render > Environment > Sky Intensity** scales HDRI samples before filtering. Compare **Diffuse Sky Raw** and **Diffuse Sky HDR** to inspect the filter. **Diffuse IBL Only** also includes material response. |
| Indirect Diffuse | Compare **Software GI Raw** with **Indirect Only** using Software GI. Both include the receiver material and spatial resolve. Raw uses the current frame before denoising. **Sky Bounce Only** isolates reflected sky light. **SSGI Raw** shows the screen-space estimate. |
| Reflections | SSR hit coordinates and sampled color, reflection sources and indirect specular contribution. |

Showcase also exposes **Frame Resources** for the first point shadow map,
SSGI source, specular IBL and response, software specular radiance, TAA color
and adapted exposure. Availability follows the resources of the last frame.
Select **Final** and enable the source pass if a resource is unavailable.
The sky views require Diffuse Sky HDR. With RELAX off, both sky views show
the same signal. Both views retain hybrid screen occlusion when it is active
in Final. Lower trace resolutions still require spatial reconstruction.
The texture strip and Views share the depth, normal and motion visualizations.
The editor draws the selection outline on the final image after postprocessing,
keeping the overlay out of exposure metering and temporal history.

For a RenderDoc comparison, use RGB with a 0–1 range and no display gamma.
Color texture previews, both sky views, raw GI views, base color, emissive
and material specular bypass exposure, tone mapping and sRGB encoding.
The UNORM output clips values outside this range. Use Pixel Inspector on
the texture strip for unclipped values. Final and isolated lighting
contributions retain their display transforms.

Debug views can change which passes run. Return to **Final** before
comparing timings in **Engine → Profile Stats** or taking a
[GPU capture](gpu-capture-tools.md). The [GPU resource guide](gpu-resources.md)
explains how targets and descriptor tables survive in-flight work.
For the exact pass conditions see the
[postprocess coordinator](../engine/source/render/source/passes/postprocess/postprocesspass.cpp),
[tone mapping pass](../engine/source/render/source/passes/postprocess/tonemappingpass.cpp)
and [output shader](../engine/shaders/postprocess/postprocess.hlsl).

[Render Graph diagnostics](../engine/source/render/source/debug/passmapdiagnostics.cpp)
uses the current frame outputs to report postprocessing stages and their dependencies.
The [resource preview](../engine/source/render/source/debug/passresourcepreview.cpp)
draws the selected texture after postprocessing. Render Graph declares the
selected input before compilation to preserve it through preview. Both are
excluded from Deploy. The Execution tab persists alongside Frame and
Postprocess. Its table uses the recorded schedule. The canvas tabs summarize
logical stages. Repeated GPU zones with the same path contribute to one
frame total before smoothing. Freeze holds the selected graph and waits for
GPU results carrying its frame ID.

## Ray-tracing hierarchies

The default Radeon Rays hierarchy is `spatial_shared_wide`. The shared
hierarchy can fall back to a flat build when instancing is unavailable.
The **BVH** tab in the Indirect Diffuse and Indirect Specular windows
exposes hierarchy and memory statistics.

Changing **Ray Tracing BVH** rebuilds the hierarchy and resets denoiser
history. Record the mode and [budget settings](../engine/include/engine/render/raytracing.h)
with each comparison.

| Menu option | `ray_tracing_bvh_mode` | Budget setting |
|---|---|---|
| Flat BVH | `flat` | None |
| Compressed BVH4 | `compressed_bvh4` | `ray_tracing_leaf_triangles` accepts 1, 2, 4 or 8. |
| Compressed Wide BLAS/TLAS | `spatial_shared_wide` | `ray_tracing_cluster_triangles` defaults to 524288. |

Compressed BVH4 converts the binary build into wide nodes and packed
triangle records (40 bytes per triangle, including the primitive ID).
The binary tree remains alive until the build fence completes. Conversion
failure keeps the flat tree as the active hierarchy. The BVH memory panel
reports the active representation, so peak memory during conversion can
exceed the displayed total. A grid that cannot encode conservative bounds
visits all children. Stack overflow falls back to scanning packed triangles.

A separate geometry revision tracks mesh-list rebuilds and transform changes
that affect ray-traceable meshes. With a stable spatial partition, instance
order, geometry buffers, filtered indices, LOD and cluster budget, the
compressed shared path can reuse bottom-level structures (BLAS) and update
the top-level structure (TLAS) for a transform edit. Moving a formerly
static mesh can change the partition and require a full build.

The editor viewport prepares opaque and masked meshes as local instances
up front. Moving a model with the gizmo then updates the TLAS and the
affected GPU surfaces without changing authored mobility. This can increase
BLAS count and preparation cost. Standalone rendering keeps the authored
partition. Mirrored winding changes and geometry layout changes can still
require a full build.

Transform refits advance the geometry revision for world-space caches, but
keep the history revision for diffuse GI, specular and diffuse sky. Rebuilding
the hierarchy advances both. During gradual sun rotation NRD switches to
shorter accumulation. A direction jump above 15 degrees in one frame, a sun
gain change or toggling sun shadows restarts the traced lighting history.

In **Details > Mobility**, mark a mesh actor or an imported model node
**Movable** before its first build to keep its geometry in local BLAS.
The setting applies to the entire subtree. Children retain their own
settings when the parent returns to **Static**. Existing levels default
to **Static**, which still allows movement and automatic promotion.
Changing mobility while rendering invalidates the partition and can cause
a rebuild. Save the level so that the next load prepares movers up front.

Each model entry accepts "mobility" ("static" or "movable") and an optional
"movable_nodes" array of objects with a zero-based "index". In C++ call
StaticMeshActor::setMobility(scene::EMobility::kMovable) for the actor or
pass the model node index as the second argument for a subtree. Flat BVH
and Compressed BVH4 still rebuild on transform changes.

See the [settings loader](../engine/source/engine/source/settings.cpp),
[renderer defaults](../engine/include/engine/render/rendersettings.h) and
[ray-scene preparation](../engine/source/render/source/raytracing/raytracingscene.cpp).
