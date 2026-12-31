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
and nonuniform scale, tilted prism pruning, triangle edges, projection depth, independent layers,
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
and validate the shared layouts and packed point shadow indices. The CPU check
also covers all one-based cosine sample codes, probe positions and visibility
bits, including the zero GGX marker and a follower of ray zero.

~~~powershell
$check = "engine\tests\render\sharedheaderscheck.hlsl"
cl /nologo /std:c++20 /TP /EHsc /DNOMINMAX /DBOREAL_RELEASE /Iengine\include /Iengine\shaders /Fo"$env:TEMP\\" /Fe"$env:TEMP\sharedheaders.exe" $check
if ($LASTEXITCODE -eq 0) { & "$env:TEMP\sharedheaders.exe" }
dxc -HV 2021 -T cs_6_6 -E computeShader -I engine/shaders -Fo "$env:TEMP\sharedheaders.dxil" $check
~~~

## Ray tracing backend selection

Run the CPU check from a Visual Studio Developer PowerShell at the repository root.
It uses fake backend factories and needs neither a GPU nor the Radeon Rays runtime.

```powershell
cl /nologo /std:c++20 /EHsc /W4 /WX /Iengine\include /Fo"$env:TEMP\raytracingselectioncheck.obj" /Fe"$env:TEMP\raytracingselectioncheck.exe" engine\tests\render\raytracingselectioncheck.cpp
if ($LASTEXITCODE -eq 0) { & "$env:TEMP\raytracingselectioncheck.exe" }
```

The check covers the Auto default for an empty or unset variable, explicit software requests,
missing device features, failed queries, unavailable pipelines,
software failure and strict DXR selection. The DXR success cases simulate a working factory.

[dxrpipelinecheck.cpp](dxrpipelinecheck.cpp) passes the production DXR pipeline descriptions to a
CPU stand-in for the pipeline manager. It validates the shader permutations, root constants and
descriptor slots. Its 3,072 startup combinations cover capability queries, the three requests,
failure at each pipeline and software availability. It checks which pipeline fails first and
whether selection stops or falls back. No graphics device or engine build is required.

~~~powershell
$check = "engine/build/checks/dxrpipelines"
New-Item -ItemType Directory -Force $check | Out-Null
$src = "engine/source/render/source"
cl /nologo /std:c++20 /utf-8 /EHsc /O2 /MD /DBOREAL_RELEASE /DNDEBUG /DNOMINMAX `
  /Iengine/include /Iengine/include/engine/render /Iengine/source/core/include "/I$src" `
  engine/tests/render/dxrpipelinecheck.cpp "$src/interface/pipelinestate.cpp" "$src/shaderpermutation.cpp" `
  "/Fo$check/" "/Fe$check/check.exe"
if ($LASTEXITCODE -eq 0) { & "$check/check.exe" }
~~~

For integration, start Showcase on `motion_vectors` with each
[startup request](../../../docs/rendering.md#ray-tracing-backend-selection). Check the device log
and the selected backend once per renderer. A strict DXR rejection must occur before scene loading
without creating a software tracer.

For a repeatable GPU test on a DXR-capable device, build the
[tracing cache check](#tracing-cache-check) and Release Showcase first. Pass the test executable
and matching runtime directory. The script starts a fresh process for each case. It keeps logs,
a private shader tree and a private shader cache under `engine/build/checks/tracing-startup/`.

~~~powershell
& engine/tests/render/check_tracing_startup.ps1 -Check "$out\tracingcachecheck.exe"
~~~

The [startup check](check_tracing_startup.ps1) runs the healthy default, forced software and
strict DXR, then rejects an invalid value. It injects a compiler error into each DXR pipeline
in its private copy. Auto must complete 38 frames on Radeon Rays with the expected reason.
Strict DXR must stop before any lighting frame. Restoring the shaders must bring back DXR with
no environment override. These runs exercise initialization and fallback, not driver faults.

## DXR acceleration structure checks

Run these commands from a Visual Studio Developer PowerShell at the repository root.
[dxrlayoutcheck.cpp](dxrlayoutcheck.cpp) only uses the D3D12 headers. It checks BLAS range
placement and addressing, TLAS update bindings, row order for mirrored affine transforms,
ray batch ranges, stage splits, CSM coverage and dispatch limits. It creates no device and needs no engine build.

```powershell
$check = "engine/build/checks/dxr"
New-Item -ItemType Directory -Force $check | Out-Null
cl /nologo /std:c++20 /utf-8 /EHsc /O2 /MD /DBOREAL_RELEASE /DNDEBUG /DNOMINMAX `
  /Iengine/include /Iengine/include/engine/render /Iengine/source/core/include `
  engine/tests/render/dxrlayoutcheck.cpp /Fo"$check/layout.obj" /Fe"$check/layout.exe"
if ($LASTEXITCODE -eq 0) { & "$check/layout.exe" }
```

[submissionretirementcheck.cpp](submissionretirementcheck.cpp) uses a simulated Direct queue.
Run it from the same Developer PowerShell after creating `$check` above. A zero exit code means
that a missing fence, partial completion and 32 successive scene replacements with two submissions
in flight all retained and destroyed their owners at the expected fence. No GPU is involved.

```powershell
cl /nologo /std:c++20 /utf-8 /EHsc /O2 /MD /DBOREAL_RELEASE /DNDEBUG /DNOMINMAX `
  /Iengine/include /Iengine/include/engine/render /Iengine/source/core/include `
  engine/tests/render/submissionretirementcheck.cpp /Fo"$check/retire.obj" /Fe"$check/retire.exe"
if ($LASTEXITCODE -eq 0) { & "$check/retire.exe" }
```

[dxraccelerationcheck.cpp](dxraccelerationcheck.cpp) requires the x64 Release engine library.
To build the GPU test without running it, use the Release compile and link command under
[Radeon Rays wide BVH check](#radeon-rays-wide-bvh-check). Set `$check` to
`"engine/build/checks/dxr"` and replace `radeonwidebvhcheck.cpp` with `dxraccelerationcheck.cpp`.
Stop after compilation. The test uses the internal D3D12 builder directly, regardless of `BOREAL_RAY_TRACING`.

**GPU run** — install Windows Graphics Tools and place the Release runtime DLLs next to
`check.exe` or on `PATH`. Run `& "$check/check.exe"` on an eligible adapter. Confirm GPU-based
validation in the log. Treat `SKIP` as unavailable hardware, never as a successful validation.

The test builds one indexed triangle at a nonzero offset. It decodes two instances after the
initial build, an in-place transform update and a replacement in three Direct submissions.
It also discards a recorded list before submission and checks invalid inputs. After the update
fence completes, releasing that TLAS must remove its scratch allocation without waiting for the
replacement fence. The BVH group must return to its original allocation count. A warning or error
from the D3D12 info queue fails the test. This check covers build commands and lifetime. It issues no traversal queries.

## DXR scene geometry check

Build [dxrgeometrycheck.cpp](dxrgeometrycheck.cpp) with the Release command in
[Radeon Rays wide BVH check](#radeon-rays-wide-bvh-check). Change `$check` to
`"engine/build/checks/dxrgeometry"` and replace `radeonwidebvhcheck.cpp` with `dxrgeometrycheck.cpp`.
Omit `/DELAYLOAD:d3d12.dll` because this test imports no D3D12 entry points.
Make the Release DLLs available on `PATH` and run `& "$check/check.exe"` without arguments.
This CPU check exercises a static singleton, BLAS sharing, different triangle sets after scaling,
mirrored winding, LOD fallback, late shading data and rejected transforms. It checks a thin triangle
at a translation of 4,096 units and compares the primitive stream after rotation, shear and scaling.
A repeated index must not force a full rebuild for ordinary motion. The test creates no graphics device.

## DXR inline query check

Build [dxrquerycheck.cpp](dxrquerycheck.cpp) with the Release command in
[Radeon Rays wide BVH check](#radeon-rays-wide-bvh-check). Change `$check` to
`"engine/build/checks/dxrquery"` and replace `radeonwidebvhcheck.cpp` with `dxrquerycheck.cpp`.
Copy the DLLs and `radeonrays-kernels` as described there.

- `& "$check/check.exe"` checks the inputs and expected hit records against CPU triangle
  intersections without creating a graphics device. Expect 512 hits and 512 misses.
- `& "$check/check.exe" --gpu` additionally enables D3D12 GPU-based validation and compares
  Radeon Rays and DXR on the same adapter. Windows Graphics Tools and both backends are required.
  Check for `PASS DXR and Radeon Rays query parity`. A `SKIP` leaves parity unverified.

The GPU test issues visibility and closest-hit queries for 1,027 rays at offset 3. It checks
untouched guard slots, inactive rays, non-unit directions, clipped intervals, both faces,
mirrored instances, primitive remapping and per-stage counters with partial CSM reuse.
For 256 of the strict rays, one interval endpoint is the nearest representable float above
or below the first hit distance. Only the exact endpoint belongs to the boundary diagnostic.
The 1,024 strict rays must agree on visibility, miss state, global triangle and barycentrics
(absolute tolerance `1e-5`). The test logs a shared edge, coplanar tie and interval boundary separately.

The same `--gpu` run also selects strict DXR through the scene factory. It builds a singleton,
replaces it with two instances sharing one mesh and activates materials after the sky-only build.
It submits a mirrored transform update without a CPU wait on the previous build. Check the moved
hits, positions, normal and tangent axes against the reference before and after a fresh build.
The test also checks first-time shading during motion, unchanged transforms, history revisions,
a winding change, failure and retry of a snapshot replacement, and an empty scene.

## DXR renderer checks

Build [tracingcachecheck](#tracing-cache-check) and [scenetransitioncheck](#scene-transition-check)
against the same x64 Release library. Run each command from the repository root in a fresh process.
The scene, lighting and timing checks verify the startup request and check backend selection
again on each sampled frame. A strict DXR run fails if the active backend changes. Auto fallback
must retain its DXR diagnostic, and a frame using traced lighting must have an active tracer.
The following example assumes both executables and their runtime dependencies are in `$out`.

~~~powershell
$data = (Resolve-Path 'samples\borealshowcase\data').Path
$previousTracing = $env:BOREAL_RAY_TRACING
$previousAsync = $env:BOREAL_ASYNC_GI
try {
    $env:BOREAL_RAY_TRACING = 'dxr'
    $env:BOREAL_ASYNC_GI = '1'
    foreach ($mode in '--switches', '--late-fallback', '--batches') {
        & "$out\tracingcachecheck.exe" $data $mode
        if ($LASTEXITCODE) { throw "DXR lighting failed for $mode" }
        & "$out\tracingcachecheck.exe" $data $mode --cpu-validation
        if ($LASTEXITCODE) { throw "DXR geometry bindings failed for $mode" }
    }
    foreach ($mode in '--full', '--dynamic', '--native', '--native-dynamic') {
        & "$out\scenetransitioncheck.exe" $data $mode
        if ($LASTEXITCODE) { throw "DXR route failed for $mode" }
    }
} finally {
    $env:BOREAL_RAY_TRACING = $previousTracing
    $env:BOREAL_ASYNC_GI = $previousAsync
}
~~~

Expect `Strict DXR active` and a successful exit. The [shared checks](raytracingchecks.hpp)
verify strict selection at creation and check recorded GI, reflection and deferred lighting
nodes on Direct even when asynchronous GI is requested. Software and Auto select their backend
on demand. Repeat the lighting switches with `BOREAL_RAY_TRACING=software` and `auto` to exercise
both paths. Verify the selected backend in the log. The `--cpu-validation` flag limits D3D12
validation to the CPU, but the test still renders on the GPU. The route test uses the D3D12
CPU debug layer. Scene checks validate lighting methods, nonempty output and history behavior.
Compare linear radiance separately.

## DXR timing comparison

Build [tracingbenchmark.cpp](tracingbenchmark.cpp) with the Release flags, includes, libraries
and runtime used for the [tracing cache check](#tracing-cache-check). Replace the source,
object and executable names in the compile command. Run from the repository root with `$out`
pointing to the directory containing the benchmark executable and both tracing runtimes.

~~~powershell
$data = (Resolve-Path 'samples\borealshowcase\data').Path
$previousTracing = $env:BOREAL_RAY_TRACING
$previousAsync = $env:BOREAL_ASYNC_GI
$previousCache = $env:BOREAL_PSO_CACHE
try {
    $env:BOREAL_ASYNC_GI = '0'
    $env:BOREAL_PSO_CACHE = 'off'
    foreach ($tag in 'dxr1','software1','software2','dxr2') {
        $env:BOREAL_RAY_TRACING = $tag -replace '\d+$',''
        & "$out\tracingbenchmark.exe" $data "$out\$tag.tsv"
        if ($LASTEXITCODE) { throw "Benchmark failed for $tag" }
    }
} finally {
    $env:BOREAL_RAY_TRACING = $previousTracing
    $env:BOREAL_ASYNC_GI = $previousAsync
    $env:BOREAL_PSO_CACHE = $previousCache
}
~~~

This test uses the [same four views](../../../agent/tasks/096-dxr-backend.md#lighting-comparison-on-the-same-adapter)
at 1920 × 1080 on Direct. It records local timestamps without target copies, ray counters or
a validation layer. The camera moves through a fixed sequence at a simulated 30 Hz. No window,
frame limiter or present is involved. Keep lighting, geometry and scene data identical across runs.
Record GPU clocks and temperature separately to identify thermal drift.

- Group TSV rows by view and tick within one run. Exclude warm-up ticks 0–63 and settling
  ticks 160–191. Compare motion 64–159 and static 192–287 separately, then pool frames.
- For each frame, compute `max(begin_ms + ms) - min(begin_ms)` over `list` rows.
  Sum only `zone` rows whose last path component starts with `RT ` for backend tracing time.
  This includes software compaction when active. A nested traversal or list would double count work.
- Check the first view's tick 0 separately for `Deferred renderer/Build DXR BLAS/TLAS`
  or `Deferred renderer/Build ray tracing scene BVH`. A camera move does not update the TLAS.
- The console reports allocator snapshots in MiB. BVH is included in DEFAULT allocations.
  Build scratch is the last build requirement. Neither that value nor sampled VRAM is a peak.

### Ray counts on the timing route

To compare ray budgets, repeat the same route with `--counts` in a separate process per backend.
Inside the same environment block, use a different file for each counter run.

~~~powershell
foreach ($backend in 'software','dxr') {
    $env:BOREAL_RAY_TRACING = $backend
    & "$out\tracingbenchmark.exe" $data "$out\$backend-counts.tsv" --counts
    if ($LASTEXITCODE) { throw "Ray counters failed for $backend" }
}
~~~

The counter run waits for each submission. It reads the previous frame at the next render and
checks the frame ID. One final render drains the last readback after all four views. Each of the
1,152 frames has one row per logical ray stage. Compare the same motion and static windows.
Use `submitted` for ray slots, `valid` for active rays, `hits` for intersections and `csm_resolved`
for sun visibility resolved by cascade maps. The two GI bounce queries share a stage.
The shared diffuse and sky primary counts once. Counter runs do not report GPU timings.

### Offline timing report

The benchmark writes a sibling `.partial` file and publishes the TSV only after all views finish
and the stream closes successfully. A failed rerun leaves the previous TSV in place. Check the
exit code before including its output in a comparison.

Build [tracingreport.cpp](tracingreport.cpp) from a Developer PowerShell. It shares the
[camera route and measurement windows](tracingroute.hpp) with the benchmark and only needs the
C++20 standard library. Reading saved files creates no graphics device.

~~~powershell
$check = "engine/build/checks/tracingreport"
New-Item -ItemType Directory -Force $check | Out-Null
cl /nologo /std:c++20 /utf-8 /EHsc /O2 /MD /W4 /WX engine/tests/render/tracingreport.cpp `
  "/Fo$check/report.obj" "/Fe$check/report.exe"
if ($LASTEXITCODE) { throw "Cannot build tracing report" }
& "$check/report.exe" software "$out/software1.tsv" "$out/software2.tsv" --vs dxr "$out/dxr1.tsv" "$out/dxr2.tsv"
if ($LASTEXITCODE) { throw "Invalid timing comparison" }
~~~

Omit `--vs` and the second group for a single report. Use `dxr` on both sides to compare DXR
revisions. Keep the executable and corresponding shader tree together for each run. Each TSV
must contain all 1,152 frames in route order. The reader checks the build marker, query paths,
software traversal children, list sequence and frame IDs. It rejects duplicate runs with the
same initial timestamp. A matching layout cannot verify shader revisions, clocks or image quality.

- Each group pools the 768 measured frames per file. The report shows motion, stationary and
  pooled samples for each view. Graph p50 and p95 use linear interpolation on sorted durations.
- `Trace` includes the ten outer query zones once. `Gen` sums both continuation generation
  stages across both signals. `Shade` sums the two primary hit shading zones. The columns report
  medians of frame totals. `Over` counts frames above the exact 30 FPS budget.
- `Cut95` estimates the uniform reduction in `Gen + Shade` needed to fit at least 95% of frames
  assuming all other work costs the same. Sort `max(0, graph - 1000/30) / (Gen + Shade)` per
  frame and take rank `ceil(0.95 * N)`. A value above 100% means those stages alone cannot close
  the gap. This estimate excludes presentation and frame pacing.

### NRD stage timings and view depth

In a profiling build, set `BOREAL_PROFILE_NRD=1` before starting the timing
benchmark above. In the TSV, look for `Pack inputs` and the dispatches below
`NRD REBLUR Diffuse`, `NRD REBLUR Specular` and `NRD RELAX Diffuse`. Repeated
names get a numeric suffix starting at 2. A history reset adds clear dispatches.
Only the first 32 dispatches per NRD call receive child timestamps to leave
room for other zones. The parent still covers the whole denoiser. Do not add
the parent to the children. Extra timestamp boundaries may change timings.
Keep instrumentation identical on both sides of any comparison.

Run `scenetransitioncheck.exe <data-root> --nrd-depth` with Release, debug names,
NRD and a tracing backend. It uses `test_pbr_material` at 1920 × 1080 and checks
the three active `NrdViewZ` allocations while varying the far plane. All three
must grow together just above 32,752 units and shrink on return. The test then
turns traced sky off to activate XeGTAO RELAX. It restores traced sky, checks
that the extra AO history retires after 30 idle submissions and requests an AO
preview to exercise reactivation. Other scene routes skip these checks.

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
and executable paths. Pass `--cpu-only` by itself to test all 64 hit cache
pipeline combinations and the CPU lifetime rules before creating a graphics device.

Run without arguments to also check buffer sizes, idle grace period, reuse and
retirement behind a pending Direct fence. The test enables the D3D12 debug layer
and GPU validation when available. `--cpu-validation` disables GPU validation
but still submits GPU work.

For the optional offscreen scene check, stage the Radeon Rays runtime alongside
the test executable and pass the Showcase data root from the repository root.

```powershell
Copy-Item -LiteralPath "$release\boreal-radeonrays.dll" -Destination $out -Force
Copy-Item -LiteralPath "$release\radeonrays-kernels" -Destination $out -Recurse -Force
& "$out\tracingcachecheck.exe" (Resolve-Path 'samples\borealshowcase\data').Path
```

The scene check renders `test_pbr_material` at 160 × 90 with the Showcase HDR
environment. It switches reflections, BRDF continuation, separate sky sampling,
single-hit tracing and disabled caches. The graph must contain exactly one
`BrdfCosineSamples` buffer for cached Full BRDF, with or without reflections,
and none for Lambert or disabled hit caching. Buffer totals include recently
used tables within the grace period. Additional frames verify the legacy shadow-only request,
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
& "$out\scenetransitioncheck.exe" $data --presets
~~~

Use Release with debug names, NRD and one of the two supported tracing backends
for `--presets`. The test applies Low, High, Medium and a two-ray custom override
on the same renderer. It checks the graph settings and both active history surface
sizes on the next two frames at each step. The three global choices use two GI hits
and 480 × 270, 1920 × 1080 and 960 × 540 receivers respectively at 1080p.
A 961 × 541 viewport must produce
241 × 136 diffuse and 481 × 271 reflection receivers with the custom divisors.
Switching to many_lights keeps these settings. The test restores PBR at 1080p,
checks TAA history at scene and viewport boundaries and samples local DXGI usage.
This is a synchronized correctness check. Use a separate run for timing.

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
Both modes require a working tracing backend. They check the two shadow passes, AO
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

For a separate startup fallback check, set `BOREAL_RAY_TRACING=software` and stage the default
route in a private directory. Omit `boreal-radeonrays.dll` first, then provide the DLL without
`radeonrays-kernels`. The renderer should identify the missing path in each
case and use SSGI. Restore both and confirm Software GI on the PBR scene.
Run each case in a fresh process.

Use `--full` instead of `--dynamic` to run the scene route with `intel_sponza`
and `village_street` as the first two stops. This loads the full scene assets
even at the small output resolution. Use `--native` for the same route at
1920 × 1080. Use `--native-repeat` to run three rounds at that resolution in one
process. Compare returns to Sponza after all three scenes have entered the cache.
The repeated native route also samples DXGI local usage on the selected adapter during each
load, upload and render sequence. The sampler sleeps 5 ms between queries. Report the observed
peak and budget, end usage, sample count and any failures. Reject incomplete memory readings.
The operating system can update its counters less frequently and short peaks can be missed.
These process-level samples complement D3D12MA allocation and block statistics.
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
reflection paths, the saved PCF limit for global Low, named preset round trips and
explicit overrides from an older Debug Menu layout. Use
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

For a native 1080p run, use the [fullscreen profile](../../../docs/command-line.md#fullscreen-software-tracing-check).
Wait for the scene, shaders and histories to settle. From a separate shell, capture a single
process with PresentMon 2.6.1. Leave enough time to return focus to the sample. Choose a new
CSV path for every run. The example uses a 15 second delay and records 70 seconds.

```powershell
$sample = Get-Process -Name BorealShowcase -ErrorAction Stop
if (@($sample).Count -ne 1) { throw 'Expected one Showcase process.' }
$csv = Join-Path $env:TEMP ("boreal-" + [guid]::NewGuid().ToString('N') + ".csv")
& PresentMon.exe --process_id $sample.Id --v1_metrics --qpc_time --delay 15 --timed 70 --terminate_after_timed --output_file $csv
if ($LASTEXITCODE) { throw 'PresentMon failed.' }
& engine/tests/render/measure_presentation.ps1 -Capture $csv
```

[The reader](measure_presentation.ps1) expects one DXGI swap chain and SyncInterval 1.
It reports drops separately and computes FPS, nearest-rank percentiles and the slowest rolling
30 intervals from `msBetweenDisplayChange`. `OverBudget` counts intervals strictly longer
than 1000/30 ms. At a 30 FPS cap, monitor refresh variation can put many intervals just
above that threshold. Check the tail separately.

To exclude camera cuts or loads with a synchronized log, pass `-QpcRange @('first-last', 'first-last')`
with the actual QPCTime of the first and last Present for each block, inclusive. Windows of 30
displayed intervals never cross blocks. Use `-CheckUncapped` only with the limiter disabled.
It requires at least 60 displayed seconds, 30 FPS on average and a p95 within 1000/30 ms.
A CSV alone cannot establish focus, resolution, camera motion or the selected backend.
Record that evidence with the [run](../../../agent/research/software-tracing-budget/release-pacing.md).
Run `& engine/tests/render/check_presentation.ps1` for synthetic controls. They cover
missed and dropped frames, disjoint ranges, invalid captures and both uncapped limits.

```powershell
cl /nologo /std:c++20 /EHsc /DNOMINMAX /Iengine\include /Fo"$env:TEMP\framepacer.obj" /c engine\source\platform\source\framepacer.cpp
if ($LASTEXITCODE -eq 0) {
    cl /nologo /std:c++20 /EHsc /DNOMINMAX /Iengine\include /Fo"$env:TEMP\framepacercheck.obj" /Fe"$env:TEMP\framepacercheck.exe" engine\tests\render\framepacercheck.cpp "$env:TEMP\framepacer.obj"
    if ($LASTEXITCODE -eq 0) { & "$env:TEMP\framepacercheck.exe" }
}
```

After a Release x64 build, exercise the idle queue shortcut, previously observed messages,
cross-thread sends, timers, close and quit with a message-only window. The same test loads
input settings from a UTF-8 directory and filename and checks the resulting camera parameters.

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

The check submits two concurrent upload bursts. After the fence completes, each list
may keep one regular page. The next recording must reuse a page at offset zero.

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
All three scene tests explicitly request Radeon Rays, including on DXR-capable hardware.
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

Run this CPU check to verify 66 sources and 246 unique stage IDs, order-independent
define sets, conflicting defines, invalid families, paired ray material
variants with and without mesh decals, separate BRDF generators for diffuse
and specular rays, local and published sample records, Wide BVH build and traversal keys,
development-only filtering and project isolation.

```powershell
New-Item -ItemType Directory -Force engine/build/checks/permutations | Out-Null
Push-Location engine/build/checks/permutations
cl /nologo /std:c++20 /EHsc /DBOREAL_RELEASE /I../../../source/render/source ../../../tests/render/shaderpermutationcheck.cpp ../../../source/render/source/shaderpermutation.cpp /Fe:permutations.exe
.\permutations.exe
Pop-Location
```

See [ShaderMake builds](../../../docs/rendering.md#shadermake-build)
for Deploy. Check that all 246 stages compile and the packer preserves 213 IDs.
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
