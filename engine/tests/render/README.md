# Rendering checks

Run each example from the repository root in **Developer PowerShell for
Visual Studio 2026** with the x64 C++ tools active. The commands assume the
default profiling and debug-name options. Build the matching
[BorealShowcase configuration](../../../docs/build.md) first to produce
the libraries and stage the DLLs. The lighting plan check runs on the CPU without engine libraries.

See [GPU resources](../../../docs/gpu-resources.md) for the lifetime and
upload rules and [Rendering a frame](../../../docs/rendering.md) for the
passes that use the shared ray scene.

## Diagnostics by configuration

These checks run on the CPU without the engine libraries. The first verifies
that an automatic name uses the assigned ID. With names disabled, it checks
that formatting arguments are skipped and explicit labels still work.
The second retires a failed timestamp submission alongside a valid one and
checks destruction and reuse. `/Gy` and `/OPT:REF` remove unrelated GPU methods.

~~~powershell
$out = 'engine\build\checks\diagnostics'
New-Item -ItemType Directory -Force $out | Out-Null
$flags = '/nologo', '/std:c++20', '/EHsc', '/MD', '/DNOMINMAX', '/DBOREAL_RELEASE', '/DNDEBUG',
    '/Iengine/include', '/Iengine/include/engine/render', '/Iengine/source/render/source', "/Fo$out\\"
cl @flags /DUSE_DEBUG_NAMES engine/tests/render/renderobjectcheck.cpp /Fe"$out\names.exe"
if ($LASTEXITCODE -eq 0) { & "$out\names.exe" }
cl @flags /DBOREAL_DEPLOY engine/tests/render/renderobjectcheck.cpp /Fe"$out\deploy.exe"
if ($LASTEXITCODE -eq 0) { & "$out\deploy.exe" }
cl @flags /DBOREAL_PROFILING /Gy engine/tests/render/gputimingsubmissioncheck.cpp `
    engine/source/render/source/debug/gpucommandlistprofiler.cpp /Fe"$out\timings.exe" /link /OPT:REF
if ($LASTEXITCODE -eq 0) { & "$out\timings.exe" }
~~~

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
3. Cancel **UI > Reset Layout** and verify the windows remain open.
   Confirm it and verify that render options survive. Confirm **Tools > Reset All
   Settings**, restart and check that overrides and pins stay cleared.
   Change manual EV before each reset and verify it survives in the current
   scene. Exit before reopening the graph and check Fit to View on restart.
   Disable detailed timings, open the same profile in a build with
   `/p:BorealUseProfiling=false`, freeze the graph and check the frame ID
   in the inspector and menu bar. Restart with profiling and verify the
   preference is still disabled.
4. Check **Auto** at 1920×1080 (100%), 2560×1440 (135%) and 3840×2160
   (200%). Switch to **Manual** at 125%, resize and restart. Verify that
   **Reset Layout** keeps the scale and **Reset All Settings** restores Auto. Check the graph, a pass inspector and Profile Stats.
   At 200%, narrow the graph to 520 pixels and check Freeze and Resume.
5. With a fixed camera, compare closed, menu bar, graph and graph with
   **Timings** in both orders. Exclude warmup and report CPU interface time
   separately from the interval between frames.

## Render thread handoff

Verify simultaneous work, snapshot isolation, early joins, error propagation
and worker reuse without a GPU. The Release check also attempts a nested
recording and verifies that the original handoff survives. Run from the
repository root.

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

## Scene jobs and shutdown

From an x64 Visual Studio Developer PowerShell, check that a failed job
blocks activation, waits for sibling work and releases captured resources.
The test covers failure both before and after the dependent job is registered,
a successful retry and handles that outlive their manager. Two concurrent
shutdown callers must both wait for accepted work and its dependents.
Scheduling during shutdown must return an empty handle.

~~~powershell
$out = 'engine\build\checks'
New-Item -ItemType Directory -Force $out | Out-Null
cl /nologo /std:c++20 /EHsc /MD /DNOMINMAX /DBOREAL_RELEASE /Iengine/include `
  engine/tests/render/scenejobscheck.cpp engine/source/core/source/jobmanager.cpp `
  /Fo"$out\\" /Fe"$out\scenejobscheck.exe"
if ($LASTEXITCODE -eq 0) { & "$out\scenejobscheck.exe" }
~~~

For [assetpreparationcheck.cpp](../scene/assetpreparationcheck.cpp) use the
[pass lifetime check](#pass-lifetime-check) compiler and link flags with a
matching Release library. Substitute the scene test's source and output names.
The test never creates a graphics device. It checks a GPU cache hit, then
submits a truncated RGBA texel and a valid one through `ResourceManager`.
It also holds the only worker to test duplicate scheduling, early consumption,
owner destruction, rejection of a later texture and rejection of the completion
job. Expect a warning for `test-texel` and a successful exit.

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
depth hierarchy selection or sky ray sharing. The matrix covers standalone SSGI fallback,
hybrid reuse, Sky Bounce, one to six surface hits, unavailable ray scenes, AO previews
and shadow consumers in isolated views. Replace `/DBOREAL_RELEASE` with
`/DBOREAL_DEPLOY` to check the shipping configuration.

```powershell
cl /nologo /std:c++20 /EHsc /DNOMINMAX /DBOREAL_RELEASE /Iengine\include /Fo"$env:TEMP\\" /Fe"$env:TEMP\lightingplancheck.exe" engine\tests\render\lightingplancheck.cpp engine\source\render\source\passes\lighting\lightingplan.cpp
if ($LASTEXITCODE -eq 0) { & "$env:TEMP\lightingplancheck.exe" }
```

A nonzero exit code identifies the failed check in the source.

## Pass lifetime check

Build BorealShowcase in Release x64 first. Run from the repository root in an x64
Visual Studio Developer PowerShell. This D3D12 check uses an offscreen output and
a scene with no meshes. It needs the Release shader dependencies and a hardware adapter.

```powershell
$out = 'engine\build\checks\passes'
New-Item -ItemType Directory -Force $out | Out-Null
$release = 'samples\borealshowcase\build\bin\x64\Release'
foreach ($file in 'dxcompiler.dll','dxil.dll','NRD.dll','WinPixEventRuntime.dll','assimp.dll') {
    Copy-Item -LiteralPath "$release\$file" -Destination $out -Force
}
cl /nologo /std:c++20 /EHsc /O2 /MD /DBOREAL_RELEASE /DBOREAL_PROFILING /DUSE_DEBUG_NAMES /DNDEBUG /DNOMINMAX `
    /Iengine/include /Iengine/include/engine/render /Iengine/source/render/source engine/tests/render/passlifetimecheck.cpp `
    /Fo"$out\passlifetimecheck.obj" /Fe"$out\passlifetimecheck.exe" /link /LTCG /DEBUG:NONE /OPT:REF /OPT:ICF `
    /LIBPATH:engine/build/lib/engine/x64/Release /LIBPATH:engine/packages/WinPixEventRuntime.1.0.240308001/bin/x64 `
    engine.lib engine/build/assimp/install/release/lib/Assimp.lib d3d12.lib dxgi.lib dxguid.lib user32.lib advapi32.lib `
    shell32.lib WinPixEventRuntime.lib ole32.lib gdi32.lib uuid.lib oleaut32.lib
if ($LASTEXITCODE -eq 0) { & "$out\passlifetimecheck.exe" }
```

The check compares pass statuses with recorded shadow and AA nodes. It checks sparse
point shadow slots, a zero cube budget, AO previews for all three methods, exposure
and TAA history imports across a depth preview, resize and method switches. It waits
for submission fences before counting textures. Exit code 0 means success.
This test does not measure frame time or compare images.

## Tracing cache check

Build Release x64 and follow the [pass lifetime check](#pass-lifetime-check)
above, substituting `tracingcachecheck` for `passlifetimecheck` in the compiler
and executable paths. Run without arguments for the cache dependency matrix,
buffer sizes, idle grace period, reuse and retirement behind a pending Direct
fence. The test enables the D3D12 debug layer and GPU validation when available.

For the optional offscreen scene check, stage the Radeon Rays runtime alongside
the test executable and pass the Showcase data root from the repository root.

```powershell
Copy-Item -LiteralPath "$release\boreal-radeonrays.dll" -Destination $out -Force
Copy-Item -LiteralPath "$release\radeonrays-kernels" -Destination $out -Recurse -Force
& "$out\tracingcachecheck.exe" (Resolve-Path 'samples\borealshowcase\data').Path
```

The scene check renders `test_pbr_material` at 160 × 90 with the Showcase HDR
environment. It switches reflections, BRDF continuation, separate sky sampling,
single-hit tracing and disabled caches. Buffer totals include recently used
tables within the grace period. Additional frames verify the legacy shadow-only request,
the cache and CSM exclusions, paired shadows, primary pairing with and without the
diffuse sky producer, and clearing all three statuses when switching back to Off.
With NRD present, check local history IDs across sample count changes, full and
half resolutions, and switches between REBLUR, temporal bilateral and RELAX.
The extra bilateral textures must survive 29 unused submissions and retire
on the 30th. Both inactive signals release their local textures. To exercise
automatic fallback, stage a separate copy of the test without `NRD.dll` and
append `--expect-fallback` after the data root. Both signals must allocate
the bilateral pairs and retain them across sample count changes.

For lighting switches, use the same executable with `--switches`. It renders
38 frames without restarting the renderer. The sequence covers both caches,
one and two surface hits, sky bounce, standalone and hybrid GI, SSR reuse,
independent reflections, disabled methods and the return from three raw views.
The test checks the effective methods, graph diagnostics and nonempty RGB
on the first and following Final frames and on each raw view. It reads the
display output, so use a separate linear HDR capture to measure radiance.

~~~powershell
& "$out\tracingcachecheck.exe" (Resolve-Path 'samples\borealshowcase\data').Path --switches
& "$out\tracingcachecheck.exe" (Resolve-Path 'samples\borealshowcase\data').Path --switches --cpu-validation
~~~

Run these commands in separate processes with Windows Graphics Tools installed.
The default check requests GPU-based validation through
`IRenderDevice::CreationDesc::enable_debug_validation_layer`. D3D12 reports
warning 1044 when `ExecuteIndirect` changes VB, IB or root bindings because
GPU validation can lose track of implicit resource promotions. Depth and
GBuffer bind geometry explicitly and use `DRAW_INDEXED` arguments from GPU
culling. Shadows and translucency use their direct paths in this mode.

The second command enables CPU validation only and exercises the normal
packed indirect draws. On a wave-capable device the first frame must include
`Batch arguments` in both runs and `Opaque Indirect Commands` only in the
packed run. Confirm that the two runs report `GPU` and `CPU` validation.
A run without the debug layer cannot establish validation coverage.
Warnings and errors fail both checks.

To check a failed initial shader compilation, stage a private copy of the
Release executable with its dependencies and a sibling `shaders` directory.
Work only in this copy. Before starting the process, prepend a conditional
`#error` to one file under `shaders/lighting`. Test each row in a fresh process.

| Shader file | Preprocessor condition | Expected with two hits, Full BRDF, caches enabled and SSR disabled |
| --- | --- | --- |
| `indirect/hit_lighting.hlsl` | `defined(SOFTWARE_GI_CONTINUE_BRDF) && defined(SOFTWARE_GI_BRDF_CACHE)` | Skip sky cache reuse, keep hit reuse |
| `indirect/ray_generation.hlsl` | `defined(SOFTWARE_GI_BRDF_CACHE)` | Skip hit reuse, keep sky reuse |
| `diffuse/software_gi_sky.hlsl` | `defined(SOFTWARE_GI_CLAIM_SKY_CACHE)` | Keep both caches on the Full BRDF path |
| `diffuse/software_gi_pixel_history.hlsl` | `defined(SOFTWARE_GI_GENERATE_RAYS) && !defined(SOFTWARE_GI_SPECULAR)` | Fall back to SSGI, keep software reflections |
| `diffuse/software_gi_pixel_history.hlsl` | `defined(SOFTWARE_GI_GENERATE_RAYS) && defined(SOFTWARE_GI_SPECULAR)` | Keep diffuse GI, skip software reflections |
| `diffuse/diffuse_primary.hlsl` | `defined(SKY_GENERATE_RAYS)` or `1` | Use environment irradiance, keep both software paths |

Enable both software paths, SSGI as the fallback and a nonzero sky. Compare
linear scene color before tone mapping with the affected option disabled
manually. Then restore the original shader and choose **Tools > Reload Shaders**.
Verify the requested path recovers in the same process, including when every
variant of `diffuse_primary` failed. Check the first two frames after a change
and compare with a repeat of the control before attributing a difference to
the fallback. Cache ownership can vary across runs.

For the late diffuse fallback regression, run both commands below. The
test flattens a single visible sphere in memory after configuring three
surface hits. The BVH remains valid, but the diffuse pass rejects the
shallow extent during preparation. The test restores the original
transform and verifies that the continuation budget recovers.

~~~powershell
& "$out\tracingcachecheck.exe" (Resolve-Path 'samples\borealshowcase\data').Path --late-fallback
& "$out\tracingcachecheck.exe" (Resolve-Path 'samples\borealshowcase\data').Path --late-fallback --cpu-validation
~~~

Both modes render on the GPU. The second uses the CPU-side D3D12 debug
layer only. With Full resolution at 160 × 90, one sample, no compaction,
no pairing and no lighting caches, the expected submitted ray counts are

| Geometry | Sky | GI continuation | Specular continuation |
| --- | --- | ---: | ---: |
| Sphere | On | 43,200 | 43,200 |
| Flat | On | 0 | 14,400 |
| Flat | Off | 0 | 0 |
| Sphere | Off | 28,800 | 28,800 |

Each case also requires 14,400 primary reflection slots. A standalone
reflection can still issue one terminal sky visibility test per slot.
The counters include inactive slots and do not measure shading dispatches.

For the shared primary window regression, run the same binary with the data
root and `--batches`. It renders three offscreen frames at 512 × 288 with
16 diffuse samples, three surface hits and paired reflections. It checks
the graph buffer sizes for a 14-sample window followed by two samples, the
two secondary ray buffers and a single reusable secondary hit buffer per
path. The counters must report 2,359,296 diffuse and 147,456 specular primary
slots without another GI primary trace. These counts include inactive slots.

~~~powershell
& "$out\tracingcachecheck.exe" (Resolve-Path 'samples\borealshowcase\data').Path --batches
~~~

## Scene transition check

Follow the [pass lifetime check](#pass-lifetime-check) build instructions with
`scenetransitioncheck` in place of `passlifetimecheck`. Stage the Radeon Rays
DLL and kernels as in the [tracing cache check](#tracing-cache-check).
Run the executable with the Showcase data root from the repository root.

~~~powershell
$data = (Resolve-Path 'samples\borealshowcase\data').Path
& "$out\scenetransitioncheck.exe" $data
& "$out\scenetransitioncheck.exe" $data --dynamic
& "$out\scenetransitioncheck.exe" $data --native-dynamic
~~~

The default route keeps one renderer alive across `test_pbr_material`,
`directional_shadows`, `many_lights` and the return to `test_pbr_material`.
Each stop checks three nonempty 160 × 90 frames, Render Graph diagnostics
and TAA history imports. The first frame must start fresh. On return, cached
models and textures must be reused if there were no evictions. The memory
log separates D3D12MA allocations from backing blocks. These figures cover
engine allocations and do not measure total process residency.

`--repeat` runs the lightweight route for 20 rounds in the same process,
sharing the end of one round with the start of the next. Compare the third
frame of each visit to the same scene. Track upload allocations separately
from default heap allocations. Command lists retain regular upload pages
across resets.

`--dynamic` moves a sphere, a point light and the sun on the PBR scene at
160 × 90. `--native-dynamic` repeats this offscreen check at 1920 × 1080.
Both modes require software tracing. They check the two shadow passes, AO
scheduling with traced sky and irradiance, and history after a camera cut.
For hard directional shadows, moving the sphere must change visibility at
pixels with unchanged nonzero depth and unchanged world normal in the RGB8
debug views. This excludes changes caused by the moving silhouette alone.
Restoring the sphere and restoring the sun must each recover the original
visibility image. The test switches between XeGTAO, compute SSAO and raster
SSAO, rejects uniform masks, then switches from FXAA back to TAA and checks
when history becomes readable. D3D12 warnings and errors fail the check
when the debug layer is available.

All routes check Render Graph control bindings against the recorded nodes.
Shadow preparation follows the active shadow consumer. The tone mapping
status must match the presence of its output texture. The recorded AO
passes must agree with the reported AO status. The dynamic routes also
switch to compute TAA debug output, disable tone mapping, exercise the
lighting and G-buffer clears, select SSGI and SSR, then disable AO.
The viewer test compares the center pixel of the base color preview and
Final against readback from the corresponding frame (one RGB8 step per
channel). Closing the viewer must remove its previews and pixel readback.

For a separate startup fallback check, stage the default route in a private
directory. Omit `boreal-radeonrays.dll` first, then provide the DLL without
`radeonrays-kernels`. The renderer should identify the missing path in each
case and use SSGI. Restore both and confirm Software GI on the PBR scene.
Run each case in a fresh process.

Use `--full` instead of `--dynamic` to run the scene route with `intel_sponza`
and `village_street` as the first two stops. This loads the full scene assets
even at the small output resolution. Use `--native` for the same route at
1920 × 1080. Use `--native-repeat` to run three rounds at that resolution in one
process. Compare returns to Sponza after all three scenes have entered the cache.
Allow enough system and GPU memory. Each frame waits for readback, so this test
checks correctness and memory use only.

For a TAA allocation failure check, use a private diagnostic build of the
dynamic PBR case. Before the first render, make `GpuResourceManager::createUniqueTexture`
return an empty handle once for the first or fourth `kPostprocess` request.
Use separate runs and check the first three frames with a stationary camera.
Expect no live TAA targets and FXAA on the first frame, four history textures
without previous imports on the second, and both previous imports on the third.
The requested AA settings must stay unchanged. Repeat without tone mapping
to confirm FXAA stays off. Compare the first readback against explicit FXAA
and AA off. The normal executable uses the real allocator throughout.

## Render quality check

Run the CPU check for preset round trips, shared pass budgets and preserved
scene and camera settings. Release also checks per-pass resets, explicit hybrid selection,
reflection paths and Debug Menu settings restored over a different startup method. Use
/DBOREAL_DEPLOY to check preset logic without Debug Menu controls.

```powershell
cl /nologo /std:c++20 /EHsc /DNOMINMAX /DBOREAL_RELEASE /Iengine\include /Fo"$env:TEMP\renderqualitycheck.obj" /Fe"$env:TEMP\renderqualitycheck.exe" engine\tests\render\renderqualitycheck.cpp
if ($LASTEXITCODE -eq 0) { & "$env:TEMP\renderqualitycheck.exe" }
```

Run the profile check from the repository root. This checks the actual sample settings
through the engine loader, including the requested window mode, trace grids, BRDF,
compaction and SSR budget. It does not create a window or measure GPU time.

```powershell
$out = New-Item -ItemType Directory -Force 'engine\build\checks\profile'
cl /nologo /std:c++20 /EHsc /DNOMINMAX /DUNICODE /D_UNICODE /DBOREAL_RELEASE `
    /Iengine\include /Iengine\include\engine\core /Fo"$($out.FullName)\\" /Fe"$out\renderprofilecheck.exe" `
    engine\tests\render\renderprofilecheck.cpp engine\source\engine\source\settings.cpp `
    engine\source\core\source\utility.cpp engine\source\core\source\log.cpp user32.lib
if ($LASTEXITCODE -eq 0) { & "$out\renderprofilecheck.exe" }
```

## D3D12 diagnostics check

[d3d12diagnosticscheck.cpp](d3d12diagnosticscheck.cpp) injects HRESULT values
at the macro boundary. It checks success including `S_FALSE`, failure returns,
single evaluation, call-site logging, last-error preservation and Debug-only
breaks. It also checks repeated idle wait failures, changes to the failing
queues, recovery, out-of-memory throttling and removal detected during
fence polling or Present in either order.
The test supplies its own logger and counts breaks. It creates no device.
Run from an x64 Visual Studio developer shell at the repository root.

```powershell
$out = New-Item -ItemType Directory -Force 'engine\build\checks\diagnostics'
foreach ($config in 'DEBUG', 'RELEASE', 'DEPLOY') {
    cl /nologo /std:c++20 /EHsc /DNOMINMAX /DUNICODE /D_UNICODE "/DBOREAL_$config" /Iengine\include `
        /Iengine\include\engine\render /Iengine\include\engine\core /Iengine\source\render\source `
        /Fo"$($out.FullName)\\" /Fe"$out\diagnostics.exe" engine\tests\render\d3d12diagnosticscheck.cpp `
        engine\source\core\source\utility.cpp user32.lib
    if ($LASTEXITCODE) { break }
    & "$out\diagnostics.exe"
    if ($LASTEXITCODE) { break }
}
```

## D3D12 device removal check

Run [deviceremovalcheck.cpp](deviceremovalcheck.cpp) in its own process.
The test calls `ID3D12Device5::RemoveDevice` on its own idle device after
submitting work to Direct, Compute and Copy. It checks the first observer,
rejection of new work and allocations, deferred resource retention and
three shutdown attempts. Include the same-queue join and empty submission
because both can return early without issuing a D3D12 command. Run all six
observers with and without the submission worker. Each process must report one removal HRESULT,
print `PASS` and exit with code zero. This does not trigger a driver reset.

Build Release x64 Showcase first. From a developer PowerShell at the repository root run

```powershell
$out = New-Item -ItemType Directory -Force 'engine\build\checks\device'
cl /nologo /std:c++20 /utf-8 /EHsc /O2 /MD /DBOREAL_RELEASE /DBOREAL_PROFILING /DUSE_DEBUG_NAMES /DNDEBUG /DNOMINMAX `
    /Iengine/include /Iengine/include/engine/render /Iengine/source/render/source engine/tests/render/deviceremovalcheck.cpp `
    /Fo"$out\check.obj" /Fe"$out\check.exe" /link /LTCG /LIBPATH:engine/build/lib/engine/x64/Release `
    /LIBPATH:engine/packages/WinPixEventRuntime.1.0.240308001/bin/x64 engine.lib engine/build/assimp/install/release/lib/Assimp.lib `
    d3d12.lib dxgi.lib dxguid.lib user32.lib advapi32.lib shell32.lib WinPixEventRuntime.lib ole32.lib gdi32.lib uuid.lib oleaut32.lib
if ($LASTEXITCODE) { throw 'Device check build failed' }
$release = Resolve-Path samples/borealshowcase/build/bin/x64/Release
$env:PATH = "$release;$env:PATH"
foreach ($mode in @('', '--threaded')) {
    foreach ($first in @('', '--shutdown-first', '--poll-first', '--wait-first', '--join-first', '--empty-first')) {
        $options = @(@($mode, $first) | Where-Object { $_ })
        $log = & "$out\check.exe" @options 2>&1
        $log
        if ($LASTEXITCODE -or @($log | Select-String 'Device removed during').Count -ne 1) {
            throw "Device check failed for $mode $first"
        }
    }
}
```

The [camera check](../scene/cameracheck.cpp) validates finite view matrices
and frustum planes, pose preservation and aliased inputs. Seven camera
warnings are expected for the invalid poses.

```powershell
$out = New-Item -ItemType Directory -Force 'engine\build\checks\camera'
cl /nologo /std:c++20 /EHsc /DNOMINMAX /DUNICODE /D_UNICODE /DNDEBUG /DBOREAL_DEPLOY /Iengine\include `
    /Iengine\include\engine\scene /Iengine\include\engine\core /Fo"$($out.FullName)\\" `
    /Fe"$out\camera.exe" engine\tests\scene\cameracheck.cpp engine\source\scene\source\camera.cpp `
    engine\source\core\source\log.cpp engine\source\core\source\utility.cpp user32.lib
if ($LASTEXITCODE -eq 0) { & "$out\camera.exe" }
```

## Render recovery check

Run [renderrecoverycheck.cpp](renderrecoverycheck.cpp) from a developer shell.
This CPU test uses fake output and fence timelines. It exercises failed
submission, a pending scene, failed idle waits, missing back buffers,
renderer rollback, retry limits and independent editor viewport sizing.
The viewport checks use a synthetic clock for repeated allocation failures,
a size change during the cooldown, recovery and cancellation.

```powershell
$out = New-Item -ItemType Directory -Force 'engine\build\checks\recovery'
cl /nologo /std:c++20 /EHsc /DNOMINMAX /DBOREAL_RELEASE /Iengine\include `
    /Fo"$($out.FullName)\\" /Fe"$out\recovery.exe" engine\tests\render\renderrecoverycheck.cpp
if ($LASTEXITCODE -eq 0) { & "$out\recovery.exe" }
```

On D3D12, exercise window and editor viewport resize independently, followed by
picking, a UI scale change, scene activation and shutdown. Check the debug
layer for early releases. Use a disposable test scene for fault injection.
A terminal submission failure ends the run. Do not expect device recreation.

## Frame pacing check

Check scheduler drift, recovery from missed deadlines, disabled pacing and a real 30 FPS
timer interval. This CPU check has no upper time bound on a busy machine. Use PresentMon
for display cadence and record foreground status separately.

```powershell
cl /nologo /std:c++20 /EHsc /DNOMINMAX /Iengine\include /Fo"$env:TEMP\framepacer.obj" /c engine\source\platform\source\framepacer.cpp
if ($LASTEXITCODE -eq 0) {
    cl /nologo /std:c++20 /EHsc /DNOMINMAX /Iengine\include /Fo"$env:TEMP\framepacercheck.obj" /Fe"$env:TEMP\framepacercheck.exe" engine\tests\render\framepacercheck.cpp "$env:TEMP\framepacer.obj"
    if ($LASTEXITCODE -eq 0) { & "$env:TEMP\framepacercheck.exe" }
}
```

After a Release x64 build, exercise the idle queue shortcut, previously observed messages,
cross-thread sends, timers, close and quit with a message-only window.

```powershell
cl /nologo /std:c++20 /EHsc /MD /DNOMINMAX /DUNICODE /DBOREAL_RELEASE /Iengine\include `
    /Fo"$env:TEMP\windowpumpcheck.obj" /Fe"$env:TEMP\windowpumpcheck.exe" engine\tests\render\windowpumpcheck.cpp `
    engine\build\lib\platform\x64\Release\platform.lib engine\build\lib\core\x64\Release\core.lib user32.lib gdi32.lib /link /LTCG
if ($LASTEXITCODE -eq 0) { & "$env:TEMP\windowpumpcheck.exe" }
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
.\engine\build\checks\gpumanagercheck.exe samples/borealshowcase/data/hdri/material_studio.btex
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
The GI and specular bounce checks compare indexed closest-hit results against the
native scene, including primitive IDs, barycentrics and original slot order at nonzero
offsets. Full and inactive batches exercise the index limit and verify that both
closest-hit and any-hit queries overwrite stale hits with misses for inactive slots.
The indexed dispatch check reads back the count, dispatch dimensions and permutation
for 0, 1, 127, 128, 129 and 262,401 active rays. It checks the 56 MiB shared
stack limit, reuse and downsizing after 30 smaller submissions, zero fences
and idle release. A separate 327,693-ray test crosses the dispatch limit
with inactive slots, nonzero offsets and a partial last group. Direct, sorted
and indexed queries must preserve hit IDs and visibility in the original order.
A layered scene exercises pending BLAS siblings and compares the fused shared hit conversion
and the SDK dispatch to CPU-translated primitive IDs. A truncated table rejects the missing
primitive in closest-hit queries while any-hit rays still see its geometry.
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

Run this CPU check to verify 65 sources and 238 unique stage IDs, order-independent
define sets, conflicting defines, invalid families, paired ray material
variants with and without mesh decals, Wide BVH build and traversal keys,
development-only filtering and project isolation.

```powershell
New-Item -ItemType Directory -Force engine/build/checks/permutations | Out-Null
Push-Location engine/build/checks/permutations
cl /nologo /std:c++20 /EHsc /DBOREAL_RELEASE /I../../../source/render/source ../../../tests/render/shaderpermutationcheck.cpp ../../../source/render/source/shaderpermutation.cpp /Fe:permutations.exe
.\permutations.exe
Pop-Location
```

See [ShaderMake builds](../../../docs/rendering.md#shadermake-build)
for Deploy. Check that all 238 stages compile and the packer preserves 205 IDs.
After building Deploy, repeat the CPU check with `/DBOREAL_COOKED_PERMUTATIONS`
and `/I../../obj/render/x64/Deploy/shadermake` added to the compile command.
This checks every ID against the generated header, including the absence of all
33 development-only variants and shared storage for identical bytecode.
It also checks the DXBC part table for a DXIL program and rejects reflection
and embedded debug data.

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
available. The test first fails creation in an empty registry, repairs the source
and checks that a clean reload signals a retry. Eight identical compute PSO
requests must then share one wrapper. A compiler error or a second edit during
compilation must preserve both the native PSO and the reload revision. The test
also verifies recovery on the same handle, cancellation without publishing,
retry of the same edit and shutdown with a pending reload. Keep pipeline jobs
enabled. The check also exercises a nested single-worker group, conflicting
dependency fingerprints across stages and repeated requests while workers are
busy. An edit made after the last click must not be published by queued work.
A stable second request must publish exactly once.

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
