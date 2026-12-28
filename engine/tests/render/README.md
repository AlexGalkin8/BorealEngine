# Rendering checks

Run each example from the repository root in **Developer PowerShell for
Visual Studio 2026** with the x64 C++ tools active. The commands assume the
default profiling and debug-name options. Build the matching
[BorealShowcase configuration](../../../docs/build.md) first to produce
the libraries and stage the DLLs. The lighting plan check runs on the CPU without engine libraries.

See [GPU resources](../../../docs/gpu-resources.md) for the lifetime and
upload rules and [Rendering a frame](../../../docs/rendering.md) for the
passes that use the shared ray scene.

## Mesh decals

Build Release first. The fixture covers negative grid coordinates, mirrored
and nonuniform scale, triangle edges, projection depth, independent layers,
oversized triangles, malformed indices, matching footprints and a stack of 19
texture indices in a single grid. Pass the Showcase data path to
load Intel Sponza and the three standalone models and compare indexed
queries against an exhaustive search. This test does not create a device.

```powershell
New-Item -ItemType Directory -Force engine/build/decals | Out-Null
$env:Path = "$(Resolve-Path samples/borealshowcase/build/bin/x64/Release);$env:Path"
cl /nologo /std:c++20 /EHsc /MD /Od /Gy /DNDEBUG /DUNICODE /D_UNICODE /DBOREAL_RELEASE /DBOREAL_PROFILING /DNOMINMAX `
  /Iengine/include /Iengine/third_party/tinygltf/source engine/tests/render/meshdecalcheck.cpp `
  /Foengine/build/decals/check.obj /Feengine/build/decals/check.exe /link /LTCG `
  engine/build/lib/engine/x64/Release/engine.lib engine/build/assimp/install/release/lib/assimp.lib user32.lib ole32.lib uuid.lib shell32.lib
if ($LASTEXITCODE -eq 0) { & engine/build/decals/check.exe samples/borealshowcase/data }
```

For a graphics check inspect GBufferAlbedo before and after Deferred Decals.
Verify coverage alpha, unlit surfaces, shared edges, thin walls and camera
motion with the prepass enabled and disabled. Check that the three converted
meshes no longer draw in Forward translucency. A scene without mesh decals
should have no Deferred Decals pass or grid bindings in ray shaders.

For ray hits, compare a painted wall in a mirror and indirect light on a
plain receiver while the wall is outside the camera frustum. Check first
and later surface hits with and without Full BRDF and hit reuse. Verify
that SSR and screen GI do not tint the same hit twice. A changed grid
should upload once before both consumers and reject stale lighting history.

## Debug Menu regression check

Use a separate copy of the Showcase settings file with `--settings` so the
check has its own Debug Menu layout. Launch from the Showcase project root.

1. Open **Render Graph** and **G-buffer**. Pin the pass, move it, select
   **Resources** and change units. Change a render option and close Showcase.
   Restart with the same settings path and verify the pin, position, tab,
   units and render option. Check that a different settings path is isolated.
2. Open **Timings** in two passes. Freeze a peak and set a baseline. Close
   one window and verify that the other can still inspect the selection.
3. Cancel **UI в†’ Reset Layout** and verify the windows remain open.
   Confirm it and verify that render options survive. Confirm **Tools в†’ Reset All
   Settings**, restart and check that overrides and pins stay cleared.
   Change manual EV before each reset and verify it survives in the current
   scene. Exit before reopening the graph and check Fit to View on restart.
   Disable detailed timings, open the same profile in a build with
   `/p:BorealUseProfiling=false`, freeze the graph and check the frame ID
   in the inspector and menu bar. Restart with profiling and verify the
   preference is still disabled.
4. Check **Auto** at 1920Г—1080 (100%), 2560Г—1440 (135%) and 3840Г—2160
   (200%). Switch to **Manual** at 125%, resize and restart. Verify that
   **Reset Layout** keeps the scale and **Reset All Settings** restores Auto. Check the graph, a pass inspector and Profile Stats.
   At 200%, narrow the graph to 520 pixels and check Freeze and Resume.
5. With a fixed camera, compare closed, menu bar, graph and graph with
   **Timings** in both orders. Exclude warmup and report CPU interface time
   separately from the interval between frames.

## Render thread handoff

Verify simultaneous work, snapshot isolation, early joins, error propagation
and worker reuse without a GPU. Run from the repository root.

~~~powershell
New-Item -ItemType Directory -Force engine/build/checks | Out-Null
cl /nologo /std:c++20 /EHsc /MD /DNOMINMAX /DBOREAL_RELEASE /DBOREAL_DEPLOY `
  /Iengine/include /Iengine/include/engine/render engine/tests/render/renderthreadcheck.cpp `
  /Fo:engine/build/checks/renderthreadcheck.obj /Fe:engine/build/checks/renderthreadcheck.exe
if ($LASTEXITCODE -eq 0) { & ./engine/build/checks/renderthreadcheck.exe }
~~~

For integrated checks, pin Render Graph with detailed timings enabled and close the interactive Debug Menu.
Compare the Main Thread Game update zone inside Prepare next simulation
with Render scene on Render Thread via CpuTimeline::getLatestFrame().
Check the same transition with a frame-bound overlay and verify that no
update is duplicated. See [task 088](../../../agent/tasks/088-render-thread.md).

## Parallel command recording

Run [rendergraphrecordingcheck.cpp](rendergraphrecordingcheck.cpp) with Release
x64 libraries. The check records four independent targets, then makes the
last pass depend on each of its predecessors in turn. It verifies worker
assignment, diagnostic order, barrier requests and the pair and serial limits.
A second case binds one shared render target on one, two and four command
lists and checks that all slices belong to a single logical raster node.

~~~powershell
New-Item -ItemType Directory -Force engine/build/checks | Out-Null
$release = Resolve-Path samples/borealshowcase/build/bin/x64/Release
$env:PATH = "$release;$env:PATH"
cl /nologo /std:c++20 /EHsc /O2 /MD /DBOREAL_RELEASE /DBOREAL_PROFILING /DUSE_DEBUG_NAMES /DNDEBUG /DNOMINMAX `
  /Iengine/include /Iengine/include/engine/render /Iengine/source/render/source `
  engine/tests/render/rendergraphrecordingcheck.cpp /Fo:engine/build/checks/rendergraphrecordingcheck.obj `
  /Fe:engine/build/checks/rendergraphrecordingcheck.exe /link /LTCG /LIBPATH:engine/build/lib/engine/x64/Release `
  /LIBPATH:engine/packages/WinPixEventRuntime.1.0.240308001/bin/x64 engine.lib `
  engine/build/assimp/install/release/lib/Assimp.lib d3d12.lib dxgi.lib dxguid.lib user32.lib advapi32.lib shell32.lib WinPixEventRuntime.lib
if ($LASTEXITCODE -eq 0) { & ./engine/build/checks/rendergraphrecordingcheck.exe }
~~~

## Shared shader headers

Compile the same translation unit as C++ and HLSL to catch name collisions
and validate the shared layouts and packed point shadow indices.

~~~powershell
$check = "engine\tests\render\sharedheaderscheck.hlsl"
cl /nologo /std:c++20 /TP /EHsc /DNOMINMAX /DBOREAL_RELEASE /Iengine\include /Iengine\shaders /Fo"$env:TEMP\\" /Fe"$env:TEMP\sharedheaders.exe" $check
if ($LASTEXITCODE -eq 0) { & "$env:TEMP\sharedheaders.exe" }
dxc -HV 2021 -T cs_6_6 -E computeShader -I engine/shaders -Fo "$env:TEMP\sharedheaders.dxil" $check
~~~

## Lighting plan check

Run this standalone check before changing GI fallback, reflection debug views,
depth hierarchy selection or sky ray sharing. Replace `/DBOREAL_RELEASE` with
`/DBOREAL_DEPLOY` to check the shipping configuration.

```powershell
cl /nologo /std:c++20 /EHsc /DNOMINMAX /DBOREAL_RELEASE /Iengine\include /Fo"$env:TEMP\\" /Fe"$env:TEMP\lightingplancheck.exe" engine\tests\render\lightingplancheck.cpp engine\source\render\source\passes\lighting\lightingplan.cpp
if ($LASTEXITCODE -eq 0) { & "$env:TEMP\lightingplancheck.exe" }
```

A nonzero exit code identifies the failed check in the source.

## Render quality check

Run the CPU check for preset round trips, shared pass budgets and preserved
scene and camera settings. Release also checks per-pass resets. Use
/DBOREAL_DEPLOY to check preset logic without Debug Menu controls.

```powershell
cl /nologo /std:c++20 /EHsc /DNOMINMAX /DBOREAL_RELEASE /Iengine\include /Fo"$env:TEMP\renderqualitycheck.obj" /Fe"$env:TEMP\renderqualitycheck.exe" engine\tests\render\renderqualitycheck.cpp
if ($LASTEXITCODE -eq 0) { & "$env:TEMP\renderqualitycheck.exe" }
```

## GPU resource manager smoke check

Use **Debug | x64** for [gpuresourcemanager_smoke.cpp](gpuresourcemanager_smoke.cpp).

```powershell
New-Item -ItemType Directory -Path engine/build/checks -Force | Out-Null
cl /nologo /std:c++20 /EHsc /MDd /DBOREAL_DEBUG /DBOREAL_PROFILING /DUSE_DEBUG_NAMES /DNOMINMAX /Iengine/include /Iengine/include/engine/render /Iengine/source/render/source `
  engine/tests/render/gpuresourcemanager_smoke.cpp `
  /Fe:engine/build/checks/gpumanagercheck.exe /Fo:engine/build/checks/gpumanagercheck.obj /link `
  /LIBPATH:engine/build/lib/engine/x64/Debug `
  /LIBPATH:engine/packages/WinPixEventRuntime.1.0.240308001/bin/x64 `
  engine.lib engine/build/assimp/install/debug/lib/Assimp.lib d3d12.lib dxgi.lib dxguid.lib user32.lib advapi32.lib shell32.lib WinPixEventRuntime.lib `
  /PDB:engine/build/checks/gpumanagercheck.pdb
```

After a successful compile, make the Debug DXC and WinPixEventRuntime DLLs
available for this PowerShell session and run the check.

```powershell
$debugOutput = Resolve-Path samples/borealshowcase/build/bin/x64/Debug
$env:PATH = "$debugOutput;$env:PATH"
.\engine\build\checks\gpumanagercheck.exe samples/borealshowcase/authoring/environments/studio_sky.hdr
```

The check exercises all six directed queue waits, same-queue ordering,
empty and invalid fences and a Copy to Compute to Direct readback. It waits
on the CPU only at the end of the readback chain. The retirement checks
ensure that only signals on Direct advance the frame lifetime counter.

The optional HDR path enables an environment cache check. It verifies that
a cache hit reuses all four textures and cache destruction restores the
original GPU allocation count and byte total. Omit the argument when running
without Showcase assets.

Graph cases cover conditional overwrites, rejection of CPU-only transitions,
rollback after partial allocation, texture and buffer reuse, barrier ordering
and RGB readback. Profiling builds also test repeated GPU zones in one frame.

The check repeats device creation and destruction three times. It verifies managed
pointer stability after resource storage grows, aligned upload suballocations
while two command lists record concurrently, page growth, fence-gated reuse,
and GPU copies from nonzero upload offsets. It also checks frame target replacement,
rollback of a staged resize, fallback texture reuse and material texture sharing.
The latter checks independent payloads, different GPU formats, changed lower
mips and release after the last handle. A synthetic local memory budget
exercises scene and handle retention, the 90% threshold, unavailable
budgets, shared textures and retirement across two real queue submissions.
The CPU asset check shares a synthetic primitive across two managers,
checks protection during import and verifies retirement after cancellation.
The allocator check creates GPU-local, upload and readback buffers and
a render target. It verifies heap counts, reserved capacity and release
back to the initial live allocation count and size.
The terrain check shrinks a 128 m terrain to 64 m, removes terrain and foliage,
and verifies that the previous buffers survive until the supplied fence. It
also destroys a populated cache and checks live UPLOAD bytes and allocations
against the baseline after collection.
The barrier check covers empty ranges and 17 render targets across the
native batch boundary. It records a reader before a writer, submits the
writer first, then reads back the last texture. It checks 85 transitions in
nine native calls, including 17 first-use transitions, 17 corrections
and 35 skipped requests.
The multi-queue graph check fans out to Compute and Copy readers. Reuse of
both a texture and a buffer must wait for both branches. It also checks a
culled overwrite, invalid queue states and an empty guarded batch between
a Compute UAV clear and Copy readback. Only the final Direct fence is waited on.
The state tracking check queues consumers first, then executes Direct, Compute,
Copy and Direct again without explicit waits. It checks UAV clear data, texture
readback, Copy decay and preservation of pending graphics work during handoffs.
The queue check submits two lists per batch on direct, compute and copy queues.
It checks empty batches, monotonic per-queue fences and readback contents over three rounds.
The descriptor check reuses a typed UAV table for two clears and verifies reclamation across three recordings.
The buffer check combines transitions with UAV ordering, reads a cleared
buffer, verifies stale state correction and checks decay across executions.
Run with the D3D12 debug layer to validate the actual resource states.
Nonzero exit means failure. The check requires no window.

## Radeon Rays wide BVH check

The following description includes **uncommitted working-tree changes**
relative to `1204218`. The expanded check adds shared BLAS/TLAS coverage,
leaf-size comparisons, treelet restructuring, transform updates and
empty-scene regressions. Use the test, shaders and libraries from the same
checkout.

[radeonwidebvhcheck.cpp](radeonwidebvhcheck.cpp) compares the Compressed BVH4 compute traversal against
the original Radeon Rays flat BVH for the same geometry and rays. The test
covers a single triangle, partial wide nodes, shuffled geometry, overlapping
depth layers, a 65,537-triangle depth stack, geometry translated far from the
world origin, miss and inactive rays, nonzero ray offsets, direct and
compacted queries, primary sorting, hierarchy replacement and return to Flat
BVH. Closest-hit primitive IDs and finite barycentrics and any-hit visibility
must match. For Compressed BVH4 the test compares leaf budgets of 1, 2, 4 and 8
triangles. The mixed-orientation
fixture also checks known hits and misses when rays are parallel to triangles and
pass through empty space in a merged leaf's bounds.
An entirely inactive 128-ray group and a partial final group exercise local
any-hit compaction and its synchronization.
An empty 512-ray range, mixed traversal lengths and the partial final range
also exercise closest-hit wave refill and hit-index preservation.
It also validates the wide-build node counts, leaf budget and GPU memory
accounting after the readback fence completes.

The shared BLAS fixture checks instance limits and the packed address budget
before creating the device. It compares Compressed
Wide BLAS/TLAS against the native SDK scene. It builds distinct geometry at zero
and nonzero offsets in one resource, exercises world-space and mirrored
local-space instances, single-instance scenes, alternate roots, sampled
traversal, and validates memory accounting and wide arena compaction.
Each shared wide build gets its own copy of the binary arena because treelet
optimization modifies the input in place. Single-triangle regressions check
known closest and any hits for rays parallel or nearly parallel to an AABB
face and for a narrow BLAS translated from X = 1,048,576 to the origin.
These checks run with direct and compacted rays.
The transform check moves a local instance before compaction and applies a
mirrored scale afterwards. It verifies closest-hit IDs and barycentrics,
any-hit visibility, compacted static offsets and the scene revision. Changing
local indices or the world-space partition must replace the hierarchy.
The surface fixture moves a mirrored instance with a nonuniform scale and
reads back its world positions and normal transform. It checks that the
static mesh stays intact, the scene bounds change, and the same GPU buffers
survive a transform edit. It also tests activating GI after a sky-only
snapshot and then moving the mesh while only the sky pass runs.
The scene check alternates between empty, valid, transparent and degenerate
geometry. It verifies that an empty revision is cached, old BVH data is
retired and the BVH can be built again after a revision change.

The test enables D3D12 GPU-based validation when available. Warnings and
errors from the D3D12 info queue both fail the check.

Build the [Radeon Rays runtime](../../third_party/radeonrays/build.ps1)
before building **Release | x64** Showcase. The command below assumes the
default Assimp build. NRD is enabled by default on x64. The render project sets `BOREAL_NRD`
and the NRD include path on its denoiser translation unit when available.

```powershell
$check = "engine/build/checks/radeonwidebvhcheck"
New-Item -ItemType Directory -Force $check | Out-Null
cl /nologo /std:c++20 /EHsc /O2 /MD /Gy /DBOREAL_RELEASE /DBOREAL_PROFILING /DUSE_DEBUG_NAMES `
  /DNDEBUG /DNOMINMAX /DUNICODE /D_UNICODE /Iengine/include /Iengine/include/engine/render `
  /Iengine/source/render/source /Iengine/source/core/include /Iengine/source/engine/source `
  /Iengine/third_party/imgui /Iengine/third_party/implot `
  engine/tests/render/radeonwidebvhcheck.cpp /Fo:$check/check.obj /Fe:$check/check.exe /link /LTCG `
  /LIBPATH:engine/build/lib/engine/x64/Release engine.lib engine/build/assimp/install/release/lib/Assimp.lib `
  /LIBPATH:engine/packages/WinPixEventRuntime.1.0.240308001/bin/x64 WinPixEventRuntime.lib `
  d3d12.lib dxgi.lib dxguid.lib kernel32.lib user32.lib gdi32.lib winspool.lib comdlg32.lib advapi32.lib `
  shell32.lib ole32.lib oleaut32.lib uuid.lib odbc32.lib odbccp32.lib delayimp.lib /DELAYLOAD:d3d12.dll
```

After a successful compile, stage the runtime next to the check executable.
The [Radeon Rays loader](../../source/render/source/interface/d3d12/d3d12radeonrays.cpp)
looks for `boreal-radeonrays.dll` beside the executable. The
[shader compiler](../../source/render/source/interface/d3d12/d3d12shadercompiler.cpp)
first checks for a sibling `shaders/` directory. In Debug and Release it
searches the executable's ancestors for `engine/shaders/` if that directory
is absent. Keeping the check under `engine/build/checks/` enables that lookup.

```powershell
$releaseOutput = Resolve-Path samples/borealshowcase/build/bin/x64/Release
Copy-Item -Path "$releaseOutput\*.dll" -Destination $check -Force
Copy-Item -LiteralPath "$releaseOutput\radeonrays-kernels" -Destination $check -Recurse -Force
& "$check\check.exe"
```

A nonzero exit status indicates that setup, a comparison or validation failed.
Check the console for the GPU-based validation status.

## Related checks

- [Point light ordering](pointlightordercheck.cpp) checks eligibility, distance
  ordering, ties and camera movement.
- [Geometry BVH](../geometry/bvhcheck.cpp) checks CPU ray queries and hit data.
- [Scene BVH](../scene/scenebvhcheck.cpp) checks model import, the upload
  handoff and changes to scene geometry. Pass a fresh scratch `.gltf` path as
  the only argument. The fixture writer truncates that file and leaves it on disk.
- [Terrain](../scene/terraincheck.cpp) checks terrain edits, sampling and walking.

## Shader source resolver

This standalone CPU check needs only the C++ tools. It tests staged and checkout paths,
project isolation, DXC candidate names, missing files, invalid paths, content changes
with an unchanged timestamp and the development shared-header snapshot.

```powershell
New-Item -ItemType Directory -Force engine/build/checks/resolver | Out-Null
Push-Location engine/build/checks/resolver
cl /nologo /std:c++20 /EHsc /DBOREAL_RELEASE /I../../../source/render/source ../../../tests/render/shadersourceresolvercheck.cpp ../../../source/render/source/shadersourceresolver.cpp /Fe:resolver.exe
.\resolver.exe
Pop-Location
```

Repeat with `BOREAL_DEBUG` or `BOREAL_DEPLOY` in place of `BOREAL_RELEASE`.

## Shader permutations

Run this CPU check to verify 65 sources and 247 unique stage IDs, order-independent
define sets, conflicting defines, invalid families, paired ray material
variants with and without mesh decals and project isolation.

```powershell
New-Item -ItemType Directory -Force engine/build/checks/permutations | Out-Null
Push-Location engine/build/checks/permutations
cl /nologo /std:c++20 /EHsc /DBOREAL_RELEASE /I../../../source/render/source ../../../tests/render/shaderpermutationcheck.cpp ../../../source/render/source/shaderpermutation.cpp /Fe:permutations.exe
.\permutations.exe
Pop-Location
```

See [ShaderMake builds](../../../docs/rendering.md#shadermake-build)
for Deploy. Check that all 247 stages compile and that 206 are embedded.
For a source-free smoke test build Showcase Deploy with
`/p:BorealDeployScene=many_lights` in a clean output directory. Verify that
no engine `shaders/` folder is needed. Keep the separate Radeon Rays runtime
and kernels. Compare with Release using the same camera and D3D12 validation.

## DXIL cache

This CPU test supplies a small synthetic payload and temporary source trees.
It verifies simultaneous requests, memory and disk reuse, input changes,
checkout relocation, missing and overridden includes, corruption recovery,
compiler and validator changes, bypass and scoped clearing.

```powershell
New-Item -ItemType Directory -Force engine/build/checks/dxil | Out-Null
Push-Location engine/build/checks/dxil
cl /nologo /std:c++20 /EHsc /DUNICODE /D_UNICODE /DNOMINMAX /DBOREAL_RELEASE `
  /I../../../include /I../../../include/engine/core /I../../../source/render/source `
  ../../../tests/render/shadercachecheck.cpp ../../../source/render/source/interface/d3d12/d3d12shadercache.cpp `
  ../../../source/render/source/shadersourceresolver.cpp ../../../source/core/source/utility.cpp `
  ../../../source/core/source/log.cpp user32.lib /Fe:cachecheck.exe
.\cachecheck.exe
Pop-Location
```

For an end-to-end check use a dedicated `BOREAL_SHADER_CACHE_DIR` and run the
same scene twice. Compare the [cache logs](../../../docs/rendering.md#runtime-dxil-cache).
Change an ordinary included file and use manual reload. Only pipelines with that
dependency should reload. Repeat without editing and expect no changes.

## Pipeline keys

Build Showcase Release first. This check exercises the same logical keys as
the in-process cache without creating a GPU device. It covers independent blending,
render target formats, depth and raster state, input and indirect layouts,
static samplers, shader defines and SDK compute bytecode.

```powershell
New-Item -ItemType Directory -Force engine/build/checks/pso | Out-Null
Push-Location engine/build/checks/pso
cl /nologo /std:c++20 /MD /EHsc /DNOMINMAX /DBOREAL_RELEASE /DBOREAL_PROFILING /DUSE_DEBUG_NAMES `
  /I../../../include /I../../../include/engine/render /I../../../source/render/source `
  ../../../tests/render/pipelinekeycheck.cpp /Fe:keys.exe /link /LTCG /OPT:REF `
  ../../lib/engine/x64/Release/engine.lib user32.lib shell32.lib d3d12.lib dxgi.lib `
  ../../../packages/WinPixEventRuntime.1.0.240308001/bin/x64/WinPixEventRuntime.lib
.\keys.exe
Pop-Location
```

## Pipeline jobs and reload

Build [pipelinejobscheck.cpp](pipelinejobscheck.cpp) with the Release renderer
and the same include paths and libraries as the pipeline key test above. Run
from a build directory under the checkout with the D3D12 runtime and DXC
available. The test sends eight identical compute PSO requests, checks that a
deliberate DXC error preserves the native PSO, verifies recovery on the same
logical handle and closes the device with a final reload pending. Keep pipeline
jobs enabled. The check also exercises a nested single-worker group and holds
all workers between a reload request and a second source edit to ensure a
late compilation cannot replace the active PSO.

1. Run Release Showcase with an isolated BOREAL_SHADER_CACHE_DIR, PSO library
   disabled and BOREAL_PIPELINE_JOBS=off. Run once with BOREAL_SHADER_CACHE=clear
   and repeat with BOREAL_SHADER_CACHE=on. Repeat both with pipeline jobs enabled.
   Compare deferred initialization wall time and check equal unique shader and
   PSO counts. The warm run should issue no DXC requests for cached permutations.
2. With D3D12 validation enabled, compare the same deterministic frames and
   exercise a resize. Repeat with the native pipeline library enabled.
3. In a private shader tree change a shared graphics source, request reload and
   continue drawing while pollShaderReload returns true. Repeat for compute.
   Verify an invalid edit preserves the old pipelines, then restore and retry.
4. Change an input after compilation but before polling. Expect the pending
   batch to be discarded. Request reload twice during a build and verify that
   only the last request publishes. Exit with work pending to exercise teardown.
