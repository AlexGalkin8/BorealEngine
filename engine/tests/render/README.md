# Rendering checks

Run each example from the repository root in **Developer PowerShell for
Visual Studio 2026** with the x64 C++ tools active. The commands assume the
default profiling and debug-name options. Build the matching
[BorealShowcase configuration](../../../docs/build.md) first to produce
the libraries and stage the DLLs. The lighting plan check runs on the CPU without engine libraries.

See [GPU resources](../../../docs/gpu-resources.md) for the lifetime and
upload rules and [Rendering a frame](../../../docs/rendering.md) for the
passes that use the shared ray scene.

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
.\engine\build\checks\gpumanagercheck.exe samples/borealshowcase/data/environments/studio_sky.hdr
```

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
